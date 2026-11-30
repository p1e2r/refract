#include "launcher/menu.h"
#include "core/log.h"
#include "imgui.h"
#include <algorithm>

namespace rf {

void MainMenu::init(Vfs& vfs, const std::string& prefDir) {
    chapters = discoverChapters(vfs);
    progressPath = prefDir + "progress.txt";
    progress = Progress::load(progressPath);
    progress.setPath(progressPath);
    progress.setChapters(chapters);
    refreshBackground(vfs);
    RF_LOG("menu: %zu chapters, phase %s, background %s", chapters.size(), phaseLabel().c_str(), background.map.c_str());
}

void MainMenu::refreshBackground(Vfs& vfs) { background = chooseBackground(progress, chapters, vfs); }

void MainMenu::onMapStarted(const std::string& map) { progress.onMapStarted(map); progress.save(); }
void MainMenu::onLevelChange(const std::string& from, const std::string& to) { progress.onLevelChange(from, to); progress.save(); }

std::string MainMenu::phaseLabel() const {
    switch (progress.phase()) {
        case MenuPhase::Fresh: return "fresh";
        case MenuPhase::InProgress: return "chapter " + std::to_string(progress.currentChapter());
        case MenuPhase::Completed: return "completed";
    }
    return "?";
}

static const ChapterInfo* chapterByNumber(const std::vector<ChapterInfo>& cs, int n) {
    for (auto& c : cs) if (c.number == n) return &c;
    return nullptr;
}

void MainMenu::draw(float dt, const std::function<void()>& settingsUI) {
    action = Action::None;
    continuing = false;
    fade = std::min(1.f, fade + dt * 1.5f);
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    // darken the left side so the menu reads over the live background
    ImVec2 p0 = vp->Pos, p1{vp->Pos.x + vp->Size.x * 0.55f, vp->Pos.y + vp->Size.y};
    bg->AddRectFilledMultiColor(p0, p1, IM_COL32(0, 0, 0, (int)(190 * fade)), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, (int)(190 * fade)));

    const MenuPhase phase = progress.phase();
    const float x = vp->Pos.x + vp->Size.x * 0.07f, y = vp->Pos.y + vp->Size.y * 0.42f;
    ImGui::SetNextWindowPos({x, y});
    ImGui::SetNextWindowBgAlpha(0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, fade);
    ImGui::Begin("##mainmenu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
    ImGui::SetWindowFontScale(2.4f);
    ImGui::TextColored({0.95f, 0.95f, 0.95f, 1}, "REFRACT");
    ImGui::SetWindowFontScale(1.0f);
    if (phase == MenuPhase::InProgress) {
        const ChapterInfo* c = chapterByNumber(chapters, progress.currentChapter());
        ImGui::TextDisabled("%s%s%s", c ? c->title.c_str() : "", c && !c->subtitle.empty() ? " - " : "", c ? c->subtitle.c_str() : "");
    } else if (phase == MenuPhase::Completed) ImGui::TextDisabled("Campaign complete");
    ImGui::Dummy({0, 18});

    ImGui::PushStyleColor(ImGuiCol_Button, {0, 0, 0, 0});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {1, 1, 1, 0.08f});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, {1, 1, 1, 0.16f});
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, {0.f, 0.5f});
    ImGui::SetWindowFontScale(1.45f);
    auto item = [&](const char* label) { return ImGui::Button(label, {360, 0}); };

    if (phase == MenuPhase::InProgress && !progress.data.lastMap.empty()) {
        if (item("CONTINUE")) { action = Action::PlayMap; mapToPlay = progress.data.lastMap; continuing = true; }
    }
    if (item(phase == MenuPhase::Fresh ? "NEW GAME" : "NEW GAME...")) {
        if (phase == MenuPhase::Fresh) { const ChapterInfo* c = chapterByNumber(chapters, 1); if (c) { action = Action::PlayMap; mapToPlay = c->startMap; } }
        else confirmNewGame = true;
    }
    if (!chapters.empty() && phase != MenuPhase::Fresh && item("CHAPTERS")) { showChapters = !showChapters; showSettings = false; showCoop = false; }
    if (item("GAME FILES")) action = Action::OpenGameFiles;
    if (coopPanel && item("CO-OP")) { showCoop = !showCoop; showChapters = false; showSettings = false; }
    if (item("OPTIONS")) { showSettings = !showSettings; showChapters = false; showCoop = false; }
    if (item("QUIT")) action = Action::Quit;
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    ImGui::End();

    const ImVec2 panelPos{vp->Pos.x + vp->Size.x * 0.42f, vp->Pos.y + vp->Size.y * 0.18f};
    const ImVec2 panelSize{vp->Size.x * 0.5f, vp->Size.y * 0.64f};
    if (showChapters) {
        ImGui::SetNextWindowPos(panelPos); ImGui::SetNextWindowSize(panelSize);
        ImGui::Begin("Chapters", &showChapters, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize);
        int unlocked = phase == MenuPhase::Completed ? (int)chapters.size() : std::max(1, progress.data.furthestChapter);
        for (auto& c : chapters) {
            bool open = c.number <= unlocked;
            ImGui::BeginDisabled(!open);
            std::string label = open ? (c.title + (c.subtitle.empty() ? "" : "  -  " + c.subtitle)) : (c.title + "  (locked)");
            if (ImGui::Selectable(label.c_str(), c.number == progress.currentChapter(), 0, {0, 28})) {
                action = Action::PlayMap; mapToPlay = c.startMap; showChapters = false;
            }
            ImGui::EndDisabled();
        }
        ImGui::End();
    }
    if (showSettings) {
        ImGui::SetNextWindowPos(panelPos); ImGui::SetNextWindowSize(panelSize);
        ImGui::Begin("Options", &showSettings, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize);
        settingsUI();
        ImGui::End();
    }
    if (showCoop && coopPanel) {
        ImGui::SetNextWindowPos(panelPos); ImGui::SetNextWindowSize(panelSize);
        ImGui::Begin("Co-op", &showCoop, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize);
        coopPanel();
        ImGui::End();
    }
    if (confirmNewGame) {
        ImGui::SetNextWindowPos({vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f}, 0, {0.5f, 0.5f});
        ImGui::Begin("Start a new game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextUnformatted("Your chapter progress stays unlocked.");
        if (ImGui::Button("Start from chapter 1", {220, 0})) {
            const ChapterInfo* c = chapterByNumber(chapters, 1);
            if (c) { action = Action::PlayMap; mapToPlay = c->startMap; }
            confirmNewGame = false;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", {120, 0})) confirmNewGame = false;
        ImGui::End();
    }
    ImGui::PopStyleVar();
}

} // namespace rf
