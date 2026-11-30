// Refract — clean-room engine that plays Portal 2 maps from YOUR OWN game files.
// MIT License. Not affiliated with Valve.
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "render/rhi.h"
#include "core/vfs.h"
#include "core/log.h"
#include "render/materials.h"
#include "game/game.h"
#include "game/elements/elements.h"
#include "launcher/importer.h"
#include "launcher/export_pack.h"
#include "launcher/menu.h"
#include "launcher/validate.h"
#include "script/vscript.h"
#include "scenes/scene_entities.h"
#include "net/session.h"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <map>

using namespace rf;

namespace {

enum class Screen { Launcher, Menu, Playing, Paused };

struct App {
    SDL_Window* win = nullptr;
    rhi::Device* dev = nullptr;
    Vfs vfs;
    MaterialSystem* ms = nullptr;
    Game* game = nullptr;
    Settings settings;
    std::string prefDir, gameRoot;
    std::vector<std::string> maps;
    Screen screen = Screen::Launcher;
    bool running = true, debugOverlay = false;
    ImportProgress import;
    std::thread importThread;
    std::string status;
    char filter[64] = "";
    int selected = -1;
    bool consoleOpen = false; char consoleBuf[256] = ""; std::vector<std::string> consoleLog;
    // autotest
    std::vector<std::string> script; size_t scriptPos = 0; int waitFrames = 0; int holdFwd = 0; std::string holdKeys; int holdTicks = 0;
    bool headlessExit = false;
    MainMenu menu;
    bool menuReady = false, menuBgLoaded = false;
    std::string pendingMap; int loadingFrames = 0;   // UI-initiated loads show a loading frame first
    // co-op (src/net)
    std::unique_ptr<net::Session> net;
    std::function<bool()> waitCond; int waitTimeout = 0;   // script: wait for a condition (netwait / netsync)
    bool noRender = false;                                 // --norender: skip drawing (headless net tests)
    int pendingHostPort = 0; std::string pendingRelay, pendingCode;   // host as soon as the next map has loaded
    bool coopDropToMenu = false;
    char coopPort[8] = "27100", coopAddr[96] = "127.0.0.1:27100", coopRelay[96] = "", coopCode[32] = "";
};
App A;

std::string pref() {
    char* p = SDL_GetPrefPath("p1e2r", "Refract");
    std::string s = p ? p : "./"; SDL_free(p); return s;
}

void mountGame() {
    A.vfs = Vfs();
    A.maps.clear();
    if (A.gameRoot.empty()) return;
    int n = A.vfs.mountGameRoot(A.gameRoot);
    for (auto& m : A.vfs.list("maps/", ".bsp")) {
        std::string s = m.substr(5, m.size() - 9);
        A.maps.push_back(s);
    }
    A.status = "Game files: " + std::to_string(n) + " mounts, " + std::to_string(A.maps.size()) + " maps";
    RF_LOG("%s", A.status.c_str());
}

void applyWindowSettings() {
    SDL_SetWindowFullscreen(A.win, A.settings.fullscreen);
    A.dev->setVsync(A.settings.vsync);
}

bool coopHost(int port, const std::string& relay, const std::string& code, std::string& msg);
bool startMap(const std::string& name) {
    setActivity("loading map %s", name.c_str());
    std::string err;
    if (!A.game->loadMap(name, err)) { A.status = "Failed to load " + name + ": " + err; RF_LOG("%s", A.status.c_str()); return false; }
    A.screen = Screen::Playing;
    SDL_SetWindowRelativeMouseMode(A.win, A.script.empty());
    if (A.menuReady) A.menu.onMapStarted(name);
    A.menuBgLoaded = false;
    if (A.net) {
        A.net->onMapLoaded();   // co-op host: re-sync the partner to the new map
        if (A.pendingHostPort || !A.pendingRelay.empty()) {
            int port = A.pendingHostPort; std::string relay = A.pendingRelay, code = A.pendingCode;
            A.pendingHostPort = 0; A.pendingRelay.clear(); A.pendingCode.clear();
            std::string msg; coopHost(port, relay, code, msg); A.status = msg; RF_LOG("%s", msg.c_str());
        }
    }
    return true;
}

// Co-op client: the host dictates the map. Same side effects as startMap, but reports the error to the session.
bool coopLoadMap(const std::string& name, std::string& err) {
    setActivity("loading map %s (co-op)", name.c_str());
    if (!A.game->loadMap(name, err)) return false;
    A.screen = Screen::Playing;
    A.consoleOpen = false;
    SDL_SetWindowRelativeMouseMode(A.win, A.script.empty());
    if (A.menuReady) A.menu.onMapStarted(name);
    A.menuBgLoaded = false;
    return true;
}

std::string saveDir() { std::string d = A.prefDir + "saves/"; std::error_code ec; std::filesystem::create_directories(d, ec); return d; }
std::string savePath(const std::string& name) { return saveDir() + name + ".sav"; }

void quickSave(const std::string& name) {
    if (A.game->saveState(savePath(name))) { A.game->lastMessage = name == "autosave" ? "Autosaved" : "Saved"; A.game->messageTime = 1.2f; }
}
// Load a save: loads its map, then restores the player/portals.
bool loadSave(const std::string& name) {
    std::string map, path = savePath(name);
    if (!Game::readSaveMap(path, map)) return false;
    std::string err;
    if (!A.game->loadMap(map, err)) { RF_LOG("load save: %s", err.c_str()); return false; }
    A.game->loadState(path);
    if (A.net) A.net->onMapLoaded();
    A.screen = Screen::Playing;
    SDL_SetWindowRelativeMouseMode(A.win, A.script.empty());
    A.menuBgLoaded = false;
    if (A.menuReady) A.menu.onMapStarted(map);
    A.game->lastMessage = "Loaded"; A.game->messageTime = 1.2f;
    return true;
}

// Queue a map load from the UI: one frame shows the loading screen, the next frame loads.
void requestMap(const std::string& name) { A.pendingMap = name; A.loadingFrames = 2; }

void loadingUI() {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(vp->Pos, {vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y}, IM_COL32(8, 9, 11, 255));
    std::string t = "Loading " + A.pendingMap + "...";
    ImVec2 ts = ImGui::CalcTextSize(t.c_str());
    dl->AddText({vp->Pos.x + vp->Size.x - ts.x - 40, vp->Pos.y + vp->Size.y - ts.y - 40}, IM_COL32(220, 220, 220, 255), t.c_str());
}

// Show the main menu over a live background map that matches the player's campaign phase.
void enterMenu() {
    if (A.net) A.net->disconnect();
    if (!A.menuReady) { A.menu.init(A.vfs, A.prefDir); A.menuReady = true; }
    else A.menu.refreshBackground(A.vfs);
    A.menuBgLoaded = false;
    std::string err;
    if (!A.menu.background.map.empty() && A.game->loadMap(A.menu.background.map, err)) A.menuBgLoaded = true;
    else A.game->unload();
    A.menu.fade = 0.f;
    A.screen = Screen::Menu;
    SDL_SetWindowRelativeMouseMode(A.win, false);
}

void saveScreenshot(const std::string& path) {
    A.dev->requestScreenshot(path);   // written at the end of this frame (scene + UI)
}

// --------------------------------------------------------------- UI
void styleUI() {
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 6; s.FrameRounding = 4; s.GrabRounding = 4; s.WindowBorderSize = 0;
    s.FramePadding = {10, 6}; s.ItemSpacing = {10, 8};
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = {0.07f, 0.08f, 0.09f, 0.97f};
    c[ImGuiCol_Button] = {0.16f, 0.36f, 0.62f, 1}; c[ImGuiCol_ButtonHovered] = {0.22f, 0.46f, 0.78f, 1}; c[ImGuiCol_ButtonActive] = {0.12f, 0.3f, 0.55f, 1};
    c[ImGuiCol_Header] = {0.85f, 0.45f, 0.1f, 0.45f}; c[ImGuiCol_HeaderHovered] = {0.95f, 0.55f, 0.15f, 0.55f}; c[ImGuiCol_HeaderActive] = {0.95f, 0.55f, 0.15f, 0.8f};
    c[ImGuiCol_FrameBg] = {0.13f, 0.14f, 0.16f, 1}; c[ImGuiCol_PlotHistogram] = {0.95f, 0.55f, 0.15f, 1};
    c[ImGuiCol_SliderGrab] = {0.95f, 0.55f, 0.15f, 1}; c[ImGuiCol_CheckMark] = {0.95f, 0.55f, 0.15f, 1};
}

// ---------------------------------------------------------------- co-op glue (src/net)
// Address "host[:port]" for relays as well; the code is the short pairing code of a refract-relay.
void splitHostPort(const std::string& in, std::string& host, uint16_t& port, uint16_t def) {
    host = in; port = def;
    size_t c = in.rfind(':');
    if (c != std::string::npos && in.find(':') == c) { host = in.substr(0, c); port = (uint16_t)std::atoi(in.c_str() + c + 1); }
}
// Host the currently loaded map (or, from the launcher, the selected one once it has loaded).
bool coopHost(int port, const std::string& relay, const std::string& code, std::string& msg) {
    if (!A.net) return false;
    if (A.game->mapName.empty() || A.screen == Screen::Launcher || A.screen == Screen::Menu) { msg = "Load a map first"; return false; }
    std::string err; bool ok;
    if (!relay.empty()) { std::string h; uint16_t p; splitHostPort(relay, h, p, 27101); ok = A.net->hostRelay(h, p, code, err); }
    else ok = A.net->host((uint16_t)port, err);
    msg = ok ? A.net->status() : "Host failed: " + err;
    return ok;
}
bool coopJoin(const std::string& addr, const std::string& relay, const std::string& code, std::string& msg) {
    if (!A.net) return false;
    std::string err; bool ok;
    if (!relay.empty()) { std::string h; uint16_t p; splitHostPort(relay, h, p, 27101); ok = A.net->connectRelay(h, p, code, err); }
    else ok = A.net->connect(addr, err);
    msg = ok ? A.net->status() : "Connect failed: " + err;
    return ok;
}

void coopUI(bool inGame) {
    if (!A.net) return;
    ImGui::SeparatorText("Co-op (Refract to Refract, 2 players)");
    if (A.net->active()) {
        ImGui::TextWrapped("%s", A.net->mode() == net::Mode::Host ? A.net->status().c_str() : A.net->hudLine().c_str());
        if (ImGui::Button(A.net->isHost() ? "Stop hosting" : "Disconnect")) { bool wasClient = A.net->isClient(); A.net->disconnect(); if (wasClient && inGame) enterMenu(); }
        return;
    }
    if (!inGame) {   // which map to host (shared with the launcher's list)
        if (A.selected < 0) for (int i = 0; i < (int)A.maps.size(); i++) if (A.maps[i].rfind("mp_coop", 0) == 0) { A.selected = i; break; }
        if (A.selected < 0 && !A.maps.empty()) A.selected = 0;
        ImGui::SetNextItemWidth(260);
        if (ImGui::BeginCombo("Map", A.selected >= 0 && A.selected < (int)A.maps.size() ? A.maps[A.selected].c_str() : "(no maps)")) {
            for (int i = 0; i < (int)A.maps.size(); i++) if (ImGui::Selectable(A.maps[i].c_str(), i == A.selected)) A.selected = i;
            ImGui::EndCombo();
        }
    }
    ImGui::SetNextItemWidth(90); ImGui::InputText("UDP port", A.coopPort, sizeof A.coopPort, ImGuiInputTextFlags_CharsDecimal);
    ImGui::SameLine();
    bool canHost = inGame || (A.selected >= 0 && A.selected < (int)A.maps.size());
    ImGui::BeginDisabled(!canHost);
    if (ImGui::Button(inGame ? "Host this map" : "Host selected map")) {
        int port = std::atoi(A.coopPort); if (port <= 0 || port > 65535) port = 27100;
        if (inGame) { std::string m; coopHost(port, "", "", m); A.status = m; }
        else { A.pendingHostPort = port; requestMap(A.maps[A.selected]); }
    }
    ImGui::EndDisabled();
    ImGui::SetNextItemWidth(220); ImGui::InputText("Address", A.coopAddr, sizeof A.coopAddr);
    ImGui::SameLine();
    if (ImGui::Button("Join")) { std::string m; coopJoin(A.coopAddr, "", "", m); A.status = m; }
    if (ImGui::TreeNode("No port forwarding? Use a relay")) {
        ImGui::SetNextItemWidth(220); ImGui::InputText("Relay host[:port]", A.coopRelay, sizeof A.coopRelay);
        ImGui::SetNextItemWidth(120); ImGui::InputText("Code", A.coopCode, sizeof A.coopCode);
        if (ImGui::Button("Host via relay")) {
            if (inGame) { std::string m; coopHost(0, A.coopRelay, A.coopCode, m); A.status = m; }
            else if (A.selected >= 0 && A.selected < (int)A.maps.size() && A.coopRelay[0]) { A.pendingRelay = A.coopRelay; A.pendingCode = A.coopCode; requestMap(A.maps[A.selected]); }
        }
        ImGui::SameLine();
        if (ImGui::Button("Join via relay")) { std::string m; coopJoin("", A.coopRelay, A.coopCode, m); A.status = m; }
        ImGui::TreePop();
    }
    ImGui::TextDisabled("Both players need the same Portal 2 files (checked on join). Ping: Q.");
}

void settingsUI() {
    bool ch = false;
    ch |= ImGui::SliderFloat("Field of view", &A.settings.fov, 60, 120, "%.0f");
    ch |= ImGui::SliderFloat("Mouse sensitivity", &A.settings.sensitivity, 0.2f, 10, "%.1f");
    ch |= ImGui::SliderInt("Portal recursion", &A.settings.portalDepth, 1, 8);
    ch |= ImGui::SliderFloat("Brightness", &A.settings.exposure, 0.5f, 2.5f, "%.2f");
    const char* texOpts[] = {"512", "1024", "2048", "4096"}; int texVals[] = {512, 1024, 2048, 4096};
    int ti = 1; for (int i = 0; i < 4; i++) if (texVals[i] == A.settings.maxTexDim) ti = i;
    if (ImGui::Combo("Texture size (on next map load)", &ti, texOpts, 4)) { A.settings.maxTexDim = texVals[ti]; ch = true; }
    bool wch = ImGui::Checkbox("Fullscreen", &A.settings.fullscreen);
    ImGui::SameLine(); wch |= ImGui::Checkbox("VSync", &A.settings.vsync);
    if (wch) { applyWindowSettings(); ch = true; }
    { const char* sub[] = {"Off", "Dialog only", "All captions"}; ch |= ImGui::Combo("Subtitles", &A.settings.subtitles, sub, 3); }
    {   // audio volumes (applied live)
        bool ach = ImGui::SliderFloat("Master volume", &A.settings.masterVolume, 0, 1, "%.2f");
        ach |= ImGui::SliderFloat("Music volume", &A.settings.musicVolume, 0, 1, "%.2f");
        ach |= ImGui::SliderFloat("Voice volume", &A.settings.voiceVolume, 0, 1, "%.2f");
        ach |= ImGui::SliderFloat("Effects volume", &A.settings.effectsVolume, 0, 1, "%.2f");
        if (ach) { if (A.game) A.settings.applyAudio(A.game->audio()); ch = true; }
    }
    if (ch) A.settings.save(A.prefDir + "settings.txt");
}

void onFileChosen(void*, const char* const* list, int) {
    if (!list || !list[0]) return;
    if (A.import.running) return;
    if (A.importThread.joinable()) A.importThread.join();
    A.import.done = false; A.import.failed = false; A.import.cancel = false;
    A.import.bytesDone = 0; A.import.bytesTotal = 0; A.import.filesDone = 0; A.import.filesTotal = 0;
    startImport(list[0], A.import, A.importThread);
}

void launcherUI() {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos); ImGui::SetNextWindowSize(vp->Size);
    ImGui::Begin("##launcher", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetWindowFontScale(2.2f);
    ImGui::TextColored({0.95f, 0.55f, 0.15f, 1}, "REFRACT");
    ImGui::SetWindowFontScale(1.0f);
    ImGui::SameLine(); ImGui::TextDisabled("  open-source engine for Portal 2 maps  -  bring your own game files");
    ImGui::Separator();

    ImGui::BeginChild("left", {vp->Size.x * 0.42f, 0}, ImGuiChildFlags_None);
    ImGui::SeparatorText("Game files");
    if (A.gameRoot.empty()) {
        ImGui::TextWrapped("No game files yet. Select your Portal 2 install: the \"Portal 2\" folder itself, or a .zip of it (Windows, Linux or macOS). Find it via Steam > Portal 2 > Manage > Browse local files.");
        ImGui::TextDisabled("On a Mac, zip the whole folder in Finder (right-click > Compress); zips over 4 GB are fine, and the .app, .dylib and Finder junk are skipped automatically.");
        ImGui::TextDisabled("Nothing is bundled or downloaded: your files are copied into Refract's data folder and checked for corruption.");
    }
    else ImGui::TextWrapped("Using: %s", A.gameRoot.c_str());
    bool busy = A.import.running;
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Import install .zip...")) {
        static const SDL_DialogFileFilter f[] = {{"Zip archives", "zip"}};
        SDL_ShowOpenFileDialog(onFileChosen, nullptr, A.win, f, 1, nullptr, false);
    }
    ImGui::SameLine();
    if (ImGui::Button("Use install folder...")) SDL_ShowOpenFolderDialog(onFileChosen, nullptr, A.win, nullptr, false);
    ImGui::EndDisabled();
    if (busy || A.import.done) {
        uint64_t t = A.import.bytesTotal, d = A.import.bytesDone;
        float fr = t ? (float)((double)d / t) : 0.f;
        char ov[96]; std::snprintf(ov, sizeof ov, "%d / %d files  (%.1f / %.1f GB)", A.import.filesDone.load(), A.import.filesTotal.load(), d / 1e9, t / 1e9);
        if (busy) { ImGui::ProgressBar(fr, {-1, 0}, ov); if (ImGui::Button("Cancel")) A.import.cancel = true; }
        ImGui::TextWrapped("%s", A.import.getMessage().c_str());
    }
    if (A.import.done && !A.import.running) {
        if (A.importThread.joinable()) A.importThread.join();
        if (!A.import.failed) { A.gameRoot = loadSavedGameRoot(); mountGame(); A.menuReady = false; enterMenu(); }
        A.import.done = false;
    }
    ImGui::BeginDisabled(A.gameRoot.empty());
    if (ImGui::Button("Check game files")) {
        A.status = "Checking every map... (see refract.log)";
        int n = validateInstall(A.vfs);
        A.status = n == 0 ? "Check passed: every map and asset loaded." : std::to_string(n) + " problem(s) found - details in refract.log (Open data folder).";
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Open data folder (log, saves)")) { std::string u = "file://" + A.prefDir; SDL_OpenURL(u.c_str()); }
    ImGui::SeparatorText("Settings");
    settingsUI();
    ImGui::SeparatorText("Controls");
    ImGui::TextDisabled("WASD move, Space jump, Ctrl crouch, Mouse look\nLMB blue portal, RMB orange portal\nEsc menu, F1 noclip, F2 debug overlay, Q ping (co-op)");
    coopUI(false);
    if (!A.status.empty()) { ImGui::Spacing(); ImGui::TextWrapped("%s", A.status.c_str()); }
    ImGui::Spacing(); ImGui::TextDisabled("Renderer: %s", A.dev->description());
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("right", {0, 0}, ImGuiChildFlags_None);
    ImGui::SeparatorText("Maps");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "Filter (e.g. sp_a1, mp_coop)", A.filter, sizeof A.filter);
    ImGui::BeginChild("maplist", {0, -48}, ImGuiChildFlags_Borders);
    std::string flt = A.filter; for (auto& c : flt) c = (char)std::tolower((unsigned char)c);
    if (!A.menuReady && !A.gameRoot.empty()) { A.menu.init(A.vfs, A.prefDir); A.menuReady = true; }
    // group: single-player by chapter (names from the install), co-op, workshop, other
    std::map<std::string, std::vector<int>> groups;   // key sorts the groups
    for (int i = 0; i < (int)A.maps.size(); i++) {
        const std::string& m = A.maps[i];
        if (!flt.empty() && m.find(flt) == std::string::npos) continue;
        std::string key;
        if (m.rfind("sp_", 0) == 0) {
            int ch = A.menuReady ? A.menu.progress.chapterOf(m) : 0;
            const ChapterInfo* info = nullptr;
            for (auto& c : A.menu.chapters) if (c.number == ch) info = &c;
            char k[16]; std::snprintf(k, sizeof k, "1_%03d", ch);
            key = std::string(k) + "|" + (info ? info->title + (info->subtitle.empty() ? "" : " - " + info->subtitle) : std::string("Single-player"));
        } else if (m.rfind("mp_", 0) == 0) key = "2_|Co-op";
        else if (m.rfind("workshop/", 0) == 0) key = "3_|Workshop";
        else key = "4_|Other";
        groups[key].push_back(i);
    }
    for (auto& [key, idx] : groups) {
        std::string label = key.substr(key.find('|') + 1) + "  (" + std::to_string(idx.size()) + ")##" + key;
        if (!ImGui::CollapsingHeader(label.c_str(), flt.empty() ? 0 : ImGuiTreeNodeFlags_DefaultOpen)) continue;
        for (int i : idx) {
            ImGui::Indent(8);
            if (ImGui::Selectable(A.maps[i].c_str(), A.selected == i, ImGuiSelectableFlags_AllowDoubleClick)) {
                A.selected = i;
                if (ImGui::IsMouseDoubleClicked(0)) requestMap(A.maps[i]);
            }
            ImGui::Unindent(8);
        }
    }
    if (A.maps.empty()) ImGui::TextDisabled("Maps appear here after importing your game files.");
    ImGui::EndChild();
    ImGui::BeginDisabled(A.selected < 0 || A.selected >= (int)A.maps.size());
    if (ImGui::Button("PLAY", {-1, 38})) requestMap(A.maps[A.selected]);
    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::End();
}

void pauseUI() {
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos({vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f}, 0, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({460, 0});
    ImGui::Begin("Paused", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoResize);
    if (ImGui::Button("Resume", {-1, 0})) { A.screen = Screen::Playing; SDL_SetWindowRelativeMouseMode(A.win, true); }
    if (ImGui::Button("Restart map", {-1, 0})) requestMap(A.game->mapName);
    if (ImGui::Button("Quit to main menu", {-1, 0})) enterMenu();
    coopUI(true);
    ImGui::SeparatorText("Settings");
    settingsUI();
    ImGui::End();
}

// ---------------------------------------------------------------- developer console
// Accepts Source-style commands so positions can be matched against the real game:
//   setpos x y z / setpos_exact x y z / setang p y [r] / map <name> / noclip / save <n> / load <n> / god-less basics
bool loadSave(const std::string& name);
void quickSave(const std::string& name);
void requestMap(const std::string& name);
void consoleExec(const std::string& line) {
    A.consoleLog.push_back("] " + line);
    {   // VScript: "script <code>" runs the rest of the line (may contain ';'), "script_execute <file>" runs a file
        size_t a = line.find_first_not_of(" \t");
        std::string t = a == std::string::npos ? "" : line.substr(a);
        std::string w = t.substr(0, t.find_first_of(" \t")); for (auto& ch : w) ch = (char)std::tolower((unsigned char)ch);
        if (w == "script" || w == "script_execute") {
            std::string arg = t.size() > w.size() ? t.substr(w.size() + 1) : "";
            ScriptSystem* ss = A.game ? A.game->scripts() : nullptr;
            if (!ss || !ss->active()) A.consoleLog.push_back("script: no map loaded");
            else if (w == "script_execute") ss->runFile(arg);
            else ss->run(arg, "console");
            return;
        }
    }
    size_t st = 0;
    while (st <= line.size()) {
        size_t e = line.find(';', st); if (e == std::string::npos) e = line.size();
        std::istringstream ss(line.substr(st, e - st)); st = e + 1;
        std::string c; if (!(ss >> c)) continue;
        for (auto& ch : c) ch = (char)std::tolower((unsigned char)ch);
        if (c == "setpos" || c == "setpos_exact") {
            Vec3 p; if (ss >> p.x >> p.y >> p.z) {
                // Source: setpos takes the eye position, setpos_exact the player origin (feet)
                A.game->origin = c == "setpos" ? p - Vec3{0, 0, A.game->ducked ? 28.f : 64.f} : p;
                A.game->velocity = {};
            }
        } else if (c == "setang" || c == "setang_exact") { float pch, yw; if (ss >> pch >> yw) { A.game->pitch = pch; A.game->yaw = yw; } }
        else if (c == "map") { std::string m; if (ss >> m) requestMap(m); }
        else if (c == "noclip") A.game->noclip = !A.game->noclip;
        else if (c == "save") { std::string n = "quick"; ss >> n; quickSave(n); }
        else if (c == "load") { std::string n = "quick"; ss >> n; loadSave(n); }
        else if (c == "getpos") {
            Vec3 o = A.game->eye(); char b[160];
            std::snprintf(b, sizeof b, "setpos %.6f %.6f %.6f;setang %.6f %.6f 0", o.x, o.y, o.z, A.game->pitch, A.game->yaw);
            A.consoleLog.push_back(b);
        } else if (c == "host") {            // host [port]
            int port = 27100; ss >> port;
            std::string m; coopHost(port, "", "", m); A.consoleLog.push_back(m); A.status = m; RF_LOG("%s", m.c_str());
        } else if (c == "host_relay") {      // host_relay <relay[:port]> <code>
            std::string relay, code; ss >> relay >> code;
            std::string m; coopHost(0, relay, code, m); A.consoleLog.push_back(m); A.status = m; RF_LOG("%s", m.c_str());
        } else if (c == "connect") {         // connect <address[:port]>
            std::string addr; ss >> addr;
            std::string m; coopJoin(addr, "", "", m); A.consoleLog.push_back(m); A.status = m; RF_LOG("%s", m.c_str());
        } else if (c == "connect_relay") {   // connect_relay <relay[:port]> <code>
            std::string relay, code; ss >> relay >> code;
            std::string m; coopJoin("", relay, code, m); A.consoleLog.push_back(m); A.status = m; RF_LOG("%s", m.c_str());
        } else if (c == "disconnect") {
            if (A.net && A.net->active()) { bool wasClient = A.net->isClient(); A.net->disconnect(); A.consoleLog.push_back("Disconnected"); if (wasClient) A.coopDropToMenu = A.script.empty(); }
            else A.consoleLog.push_back("Not in a co-op session");
        } else if (c == "net_sim") {         // net_sim <one-way latency ms> [jitter ms] [loss %]  (testing aid)
            int lat = 0, jit = 0; float loss = 0; ss >> lat >> jit >> loss;
            if (A.net) { A.net->setSim({lat, jit, loss}); A.consoleLog.push_back("net_sim latency " + std::to_string(lat) + " ms, jitter " + std::to_string(jit) + " ms, loss " + std::to_string((int)loss) + "%"); }
        } else if (c == "ping") { if (A.net) A.net->pingFromView(); }
        else if (c == "net_predict") { int v = 1; ss >> v; if (A.net) A.net->setPredict(v != 0); }
        else if (c == "net_status") { if (A.net) { A.consoleLog.push_back(A.net->status()); A.consoleLog.push_back(A.net->describe()); } }
        else A.consoleLog.push_back("Unknown command: " + c);
    }
    if (A.consoleLog.size() > 200) A.consoleLog.erase(A.consoleLog.begin(), A.consoleLog.begin() + 50);
}

void consoleUI() {
    if (!A.consoleOpen) return;
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos({vp->Pos.x + 20, vp->Pos.y + 20});
    ImGui::SetNextWindowSize({vp->Size.x * 0.6f, vp->Size.y * 0.45f}, ImGuiCond_Once);
    ImGui::Begin("Console", &A.consoleOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::BeginChild("log", {0, -32}, ImGuiChildFlags_Borders);
    for (auto& l : A.consoleLog) ImGui::TextUnformatted(l.c_str());
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    if (ImGui::InputText("##cmd", A.consoleBuf, sizeof A.consoleBuf, ImGuiInputTextFlags_EnterReturnsTrue)) {
        if (A.consoleBuf[0]) consoleExec(A.consoleBuf);
        A.consoleBuf[0] = 0;
        ImGui::SetKeyboardFocusHere(-1);
    }
    ImGui::End();
    if (!A.consoleOpen && A.screen == Screen::Playing) SDL_SetWindowRelativeMouseMode(A.win, true);
}

void hudUI() {
    drawCaptions(A.settings.subtitles);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 c{vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f};
    auto col = [](Vec3 v, bool on) { return ImGui::GetColorU32(ImVec4{v.x, v.y, v.z, on ? 1.f : 0.35f}); };
    // split crosshair: left arc = blue, right arc = orange (filled when that portal exists)
    const int pb = A.game->portalBase;   // co-op client: its own pair is portals[2..3]
    dl->PathArcTo(c, 14, kPi * 0.65f, kPi * 1.35f, 16); dl->PathStroke(col(A.game->portals[pb].color, A.game->portals[pb].placed), ImDrawFlags_None, 3.0f);
    dl->PathArcTo(c, 14, -kPi * 0.35f, kPi * 0.35f, 16); dl->PathStroke(col(A.game->portals[pb + 1].color, A.game->portals[pb + 1].placed), ImDrawFlags_None, 3.0f);
    if (A.net && A.net->active()) {   // connection / latency + ping markers
        std::string h = A.net->hudLine();
        ImVec2 ts = ImGui::CalcTextSize(h.c_str());
        dl->AddText({vp->Pos.x + vp->Size.x - ts.x - 12, vp->Pos.y + 8}, IM_COL32(190, 235, 255, 230), h.c_str());
        for (const Game::NetPing& p : A.game->netPings) {
            float sx, sy;
            if (!A.game->project(p.pos + Vec3{0, 0, 64}, (int)vp->Size.x, (int)vp->Size.y, sx, sy)) continue;
            char b[64]; std::snprintf(b, sizeof b, "%s ping  %.0f ft", p.owner == 0 ? "Your" : "Partner's", length(p.pos - A.game->eye()) / 12.f);
            ImVec2 bs = ImGui::CalcTextSize(b);
            dl->AddText({vp->Pos.x + sx - bs.x * 0.5f, vp->Pos.y + sy - 8}, IM_COL32(255, 255, 255, 235), b);
        }
    }
    dl->AddCircleFilled(c, 1.6f, IM_COL32(255, 255, 255, 220));
    if (A.game->messageTime > 0) {
        ImVec2 ts = ImGui::CalcTextSize(A.game->lastMessage.c_str());
        dl->AddText({c.x - ts.x * 0.5f, c.y + 40}, IM_COL32(255, 255, 255, (int)(255 * std::min(1.f, A.game->messageTime))), A.game->lastMessage.c_str());
    }
    if (A.debugOverlay) {
        char buf[256];
        Vec3 o = A.game->origin, v = A.game->velocity;
        std::snprintf(buf, sizeof buf, "%s  %.0f fps\npos %.1f %.1f %.1f  ang %.1f %.1f\nvel %.0f (%.0f %.0f %.0f) %s%s\nteleports %d",
                      A.game->mapName.c_str(), ImGui::GetIO().Framerate, o.x, o.y, o.z, A.game->pitch, A.game->yaw,
                      length(v), v.x, v.y, v.z, A.game->onGround ? "ground " : "air ", A.game->noclip ? "noclip" : "", A.game->teleports);
        dl->AddText({vp->Pos.x + 10, vp->Pos.y + 10}, IM_COL32(255, 255, 255, 230), buf);
        auto ps = A.game->particles().stats();
        std::snprintf(buf, sizeof buf, "particles: %d systems, %d alive, %d drawn (%d defs)", ps.systems, ps.particles, ps.drawn, ps.definitions);
        dl->AddText({vp->Pos.x + 10, vp->Pos.y + 10 + ImGui::GetTextLineHeight() * 4}, IM_COL32(255, 255, 255, 230), buf);
    }
}

// --------------------------------------------------------------- autotest scripting (for CI / headless checks)
// commands: map <name> | pos x y z | ang pitch yaw | wait N | fwd N | shoot blue|orange | shot file.png | noclip 0|1 | quit
void runScript(Input& in) {
    if (A.waitCond) {   // netwait / netsync: wall-clock deadline in A.waitTimeout (SDL ticks)
        if (A.waitCond()) A.waitCond = nullptr;
        else if ((int64_t)SDL_GetTicks() > (int64_t)A.waitTimeout) { RF_LOG("NETWAIT timeout"); A.waitCond = nullptr; }
        else return;
    }
    if (A.waitFrames > 0) { A.waitFrames--; return; }
    if (A.holdTicks > 0) {   // hold <keys> <ticks>: w a s d = move, j = jump, c = crouch
        A.holdTicks--;
        for (char k : A.holdKeys) { if (k == 'w') in.fwd = true; else if (k == 's') in.back = true; else if (k == 'a') in.left = true; else if (k == 'd') in.right = true; else if (k == 'j') in.jump = true; else if (k == 'c') in.duck = true; }
        return;
    }
    if (A.holdFwd > 0) { A.holdFwd--; in.fwd = true; return; }
    while (A.scriptPos < A.script.size()) {
        std::istringstream ss(A.script[A.scriptPos++]);
        std::string cmd; ss >> cmd;
        if (cmd.empty() || cmd[0] == '#') continue;
        RF_LOG("script: %s", A.script[A.scriptPos - 1].c_str());
        if (cmd == "map") { std::string m; ss >> m; if (!startMap(m)) { A.running = false; } return; }
        if (cmd == "pos") { ss >> A.game->origin.x >> A.game->origin.y >> A.game->origin.z; A.game->velocity = {}; continue; }
        if (cmd == "ang") { ss >> A.game->pitch >> A.game->yaw; continue; }
        if (cmd == "wait") { ss >> A.waitFrames; return; }
        if (cmd == "fwd") { ss >> A.holdFwd; return; }
        if (cmd == "hold") { ss >> A.holdKeys >> A.holdTicks; return; }
        if (cmd == "netpredict") { int v = 1; ss >> v; if (A.net) A.net->setPredict(v != 0); continue; }
        if (cmd == "noclip") { int v; ss >> v; A.game->noclip = v; continue; }
        if (cmd == "pstats") { auto ps = A.game->particles().stats(); RF_LOG("PSTATS systems %d particles %d drawn %d defs %d files %d unknown %d",
                                     ps.systems, ps.particles, ps.drawn, ps.definitions, ps.files, ps.unknownFunctions); continue; }
        if (cmd == "particle") {   // particle <system> x y z [pitch yaw roll]
            std::string n; Vec3 o, a; ss >> n >> o.x >> o.y >> o.z;
            if (!(ss >> a.x >> a.y >> a.z)) a = {};
            if (!A.game->particles().spawn(n, o, a)) RF_LOG("script: particle %s: not found", n.c_str());
            continue;
        }
        if (cmd == "prop") {   // prop <model> x y z pitch yaw roll [seq=<name|index>] [cycle=0..1] [body=N] [pp=<pose param>] [skin=N]
            std::string m, kv, seq; Vec3 o, a; float cyc = 0, pp = 0; int body = 0, skin = 0;
            ss >> m >> o.x >> o.y >> o.z >> a.x >> a.y >> a.z;
            while (ss >> kv) {
                size_t eq = kv.find('=');
                if (eq == std::string::npos) continue;
                std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
                if (k == "seq") seq = v; else if (k == "cycle") cyc = (float)std::atof(v.c_str()); else if (k == "body") body = std::atoi(v.c_str());
                else if (k == "pp") pp = (float)std::atof(v.c_str()); else if (k == "skin") skin = std::atoi(v.c_str());
            }
            A.game->addDebugProp(m, o, a, seq, cyc, body, pp, skin); continue; }
        if (cmd == "shoot") { std::string w; ss >> w; if (w == "blue") in.fireBlue = true; else in.fireOrange = true; return; }
        if (cmd == "shot") { std::string f; ss >> f; saveScreenshot(f); return; }   // captures the frame rendered next
        if (cmd == "print") { Vec3 o = A.game->origin; RF_LOG("STATE map %s pos %.1f %.1f %.1f yaw %.1f pitch %.1f teleports %d blue %d orange %d",
            A.game->mapName.c_str(), o.x, o.y, o.z, A.game->yaw, A.game->pitch, A.game->teleports, A.game->portals[0].placed, A.game->portals[1].placed); continue; }
        if (cmd == "menu") { enterMenu(); return; }
        if (cmd == "mover") { std::string n; ss >> n; float pos = -1; A.game->sim().moverPosition(n, pos); RF_LOG("MOVER %s %.2f", n.c_str(), pos); continue; }
        if (cmd == "use") { in.use = true; return; }
        if (cmd == "objs") { for (auto& o : A.game->sim().objects()) if (o.dynamic) RF_LOG("OBJ %s pos %.1f %.1f %.1f carried %d visible %d", o.classname.c_str(), o.xf.o.x, o.xf.o.y, o.xf.o.z, o.carried, o.visible); continue; }
        if (cmd == "input") { std::string t, i, p; ss >> t >> i; std::getline(ss, p); A.game->sim().input(t, i, p.empty() ? "" : p.substr(1)); continue; }
        if (cmd == "con") { std::string rest; std::getline(ss, rest); consoleExec(rest.substr(rest.find_first_not_of(' ') == std::string::npos ? 0 : rest.find_first_not_of(' '))); continue; }
        if (cmd == "save") { std::string n; ss >> n; quickSave(n); continue; }
        if (cmd == "load") { std::string n; ss >> n; if (!loadSave(n)) RF_LOG("script: load %s failed", n.c_str()); return; }
        if (cmd == "scene") { std::string f; ss >> f; playScene(f); continue; }          // play a scenes/*.vcd
        if (cmd == "subtitles") { ss >> A.settings.subtitles; continue; }              // 0 off, 1 dialog, 2 all
        if (cmd == "caption") { std::string t; float d = 3; ss >> t >> d; showCaption(t, d); continue; }
        if (cmd == "elem") { std::string r; std::getline(ss, r); A.game->sim().elements().script(r); continue; }   // test elements
        if (cmd == "vscript") { std::string code; std::getline(ss, code); consoleExec("script" + code); continue; }   // run Squirrel code
        if (cmd == "gel") { std::string r; std::getline(ss, r); A.game->gelScript(r); continue; }   // gels / turrets / player health tests
        // ---- co-op (src/net): host [port] | connect addr | disconnect | netsim lat jit loss | netwait connected|failed|disconnected [ms]
        //      | netsync tag [ms] | netprint [door] [button] | netstat | netstatus | ping
        if (cmd == "host") { int port = 27100; ss >> port; std::string m; coopHost(port, "", "", m); RF_LOG("NET %s", m.c_str()); continue; }
        if (cmd == "connect") { std::string a; ss >> a; std::string m; coopJoin(a, "", "", m); RF_LOG("NET %s", m.c_str()); continue; }
        if (cmd == "disconnect") { if (A.net) A.net->disconnect(); continue; }
        if (cmd == "netsim") { int lat = 0, jit = 0; float loss = 0; ss >> lat >> jit >> loss; if (A.net) A.net->setSim({lat, jit, loss}); RF_LOG("NETSIM latency %d jitter %d loss %.1f", lat, jit, loss); continue; }
        if (cmd == "netwait") {
            std::string what; int ms = 20000; ss >> what >> ms;
            A.waitTimeout = (int)(SDL_GetTicks() + (uint32_t)ms);
            A.waitCond = [what]() {
                if (!A.net) return true;
                if (what == "connected") return A.net->partnerPlaying() || A.net->clientPlaying();
                if (what == "failed") return !A.net->active();
                if (what == "disconnected") return !A.net->active() || (A.net->isHost() && !A.net->partnerPlaying());
                return true;
            };
            return;
        }
        if (cmd == "netsync") {
            std::string tag; int ms = 30000; ss >> tag >> ms;
            if (A.net) A.net->sendSync(tag);
            A.waitTimeout = (int)(SDL_GetTicks() + (uint32_t)ms);
            A.waitCond = [tag]() { return !A.net || !A.net->active() || A.net->gotSync(tag); };
            return;
        }
        if (cmd == "rpos") {   // host: teleport the co-op partner (test aid)
            Sim& sm = A.game->sim(); Vec3 p; ss >> p.x >> p.y >> p.z;
            if (sm.remote.active) { sm.remote.origin = p; sm.remote.velocity = {}; sm.remote.onGround = false; } continue;
        }
        if (cmd == "canfire") { int a = 1, b = 1; ss >> a >> b; A.game->sim().canFire[0] = a != 0; A.game->sim().canFire[1] = b != 0; continue; }
        if (cmd == "netstat") { if (A.net) RF_LOG("%s", A.net->describe().c_str()); continue; }
        if (cmd == "netstatus") { if (A.net) RF_LOG("NETSTATUS active %d state %s", A.net->active() ? 1 : 0, A.net->status().c_str()); continue; }
        if (cmd == "ping") { if (A.net) A.net->pingFromView(); continue; }
        if (cmd == "netprint") {
            std::string door = "rf_door", button = "rf_button"; ss >> door >> button;
            Sim& sm = A.game->sim();
            Vec3 me = A.game->origin, other = A.net && A.net->isHost() ? sm.remote.origin : A.game->netAvatar.origin;
            float dp = -1; sm.moverPosition(door, dp);
            const SimObject* bt = sm.findObject(button);
            std::string cubes;
            for (auto& o : sm.objects()) if (o.classname == "prop_weighted_cube") {
                char b[96]; std::snprintf(b, sizeof b, " cube %.1f %.1f %.1f", o.xf.o.x, o.xf.o.y, o.xf.o.z); cubes += b; }
            std::string pt;
            for (int k = 0; k < 4; k++) if (A.game->portals[k].placed) { char b[96]; const Portal& q = A.game->portals[k];
                std::snprintf(b, sizeof b, " p%d %.1f %.1f %.1f n %.2f %.2f %.2f", k, q.o.x, q.o.y, q.o.z, q.f.x, q.f.y, q.f.z); pt += b; }
            cubes += pt;
            RF_LOG("NETSTATE role %s local %.1f %.1f %.1f remote %.1f %.1f %.1f portals %d%d%d%d door %.2f button %d%s",
                   A.net ? (A.net->isHost() ? "host" : A.net->isClient() ? "client" : "off") : "off", me.x, me.y, me.z, other.x, other.y, other.z,
                   A.game->portals[0].placed, A.game->portals[1].placed, A.game->portals[2].placed, A.game->portals[3].placed,
                   dp, bt && bt->activated ? 1 : 0, cubes.c_str());
            continue;
        }
        if (cmd == "quit") { A.running = false; return; }
    }
}

} // namespace

int main(int argc, char** argv) {
    std::string argMap, argRoot, argScript, argImport; std::vector<std::string> argMounts;
    int argW = 1600, argH = 900;
    std::string argRenderer; bool argValidate = false;
    int argHostPort = 0; std::string argConnect, argRelay, argCode; net::SimConfig argSim;
    if (const char* env = SDL_getenv("REFRACT_RENDERER")) argRenderer = env;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--map") argMap = next();
        else if (a == "--root") argRoot = next();
        else if (a == "--script") argScript = next();
        else if (a == "--import") argImport = next();
        else if (a == "--mount") argMounts.push_back(next());
        else if (a == "--size") { argW = std::atoi(next().c_str()); argH = std::atoi(next().c_str()); }
        else if (a == "--renderer") argRenderer = next();
        else if (a == "--vk-validate") argValidate = true;
        else if (a == "--norender") A.noRender = true;
        else if (a == "--host") { argHostPort = 27100; if (i + 1 < argc && std::isdigit((unsigned char)argv[i + 1][0])) argHostPort = std::atoi(argv[++i]); }
        else if (a == "--connect") argConnect = next();
        else if (a == "--relay") argRelay = next();      // --relay host[:port] --code CODE  with --host (or --connect): meet through a refract-relay
        else if (a == "--code") argCode = next();
        else if (a == "--netsim") { std::string v = next(); std::replace(v.begin(), v.end(), ',', ' '); std::istringstream ns(v); ns >> argSim.latencyMs >> argSim.jitterMs >> argSim.lossPct; }
        else if (a == "--check") {
            // refract --check [map1,map2] [--root <install>] : headless parser pass over the install
            std::string list = (i + 1 < argc && argv[i + 1][0] != '-') ? argv[++i] : "";
            for (int j = i + 1; j < argc; j++) if (std::string(argv[j]) == "--root" && j + 1 < argc) argRoot = argv[++j];
            std::vector<std::string> only;
            for (size_t s0 = 0; s0 < list.size();) { size_t e = list.find(',', s0); if (e == std::string::npos) e = list.size(); if (e > s0) only.push_back(list.substr(s0, e - s0)); s0 = e + 1; }
            std::string lp = pref() + "refract.log";
            if (std::FILE* f = std::fopen(lp.c_str(), "w")) rf::logFile() = f;
            rf::installCrashHandler();
            std::string root = argRoot.empty() ? rf::loadSavedGameRoot() : argRoot;
            if (root.empty()) { RF_LOG("check: no game files imported yet (use --root <Portal 2 folder>)"); return 2; }
            rf::Vfs vfs; vfs.mountGameRoot(root);
            int problems = rf::validateInstall(vfs, only);
            RF_LOG("log written to %s", lp.c_str());
            return problems == 0 ? 0 : 1;
        }
        else if (a == "--export-pack") {
            // refract --export-pack out.zip sp_a1_intro1,sp_a2_laser_intro [--no-ui] [--root <install>]
            std::string out = next(), list = next();
            rf::ExportOptions opt;
            for (int j = i + 1; j < argc; j++) {
                std::string o = argv[j];
                if (o == "--no-ui") opt.withUI = false;
                else if (o == "--no-sounds") opt.withSounds = false;
                else if (o == "--root" && j + 1 < argc) argRoot = argv[++j];
            }
            std::vector<std::string> maps;
            for (size_t s = 0; s <= list.size();) {
                size_t e = list.find(',', s); if (e == std::string::npos) e = list.size();
                if (e > s) maps.push_back(list.substr(s, e - s));
                s = e + 1;
            }
            std::string root = argRoot.empty() ? rf::loadSavedGameRoot() : argRoot;
            if (root.empty() || out.empty() || maps.empty()) {
                RF_LOG("usage: refract --export-pack <out.zip> <map1,map2,...> [--root <Portal 2 folder>] [--no-ui] [--no-sounds]");
                return 2;
            }
            rf::Vfs vfs; vfs.mountGameRoot(root);
            rf::ExportReport rep;
            bool ok = rf::exportPack(vfs, maps, out, opt, rep);
            for (auto& m : rep.missing) RF_LOG("  missing: %s", m.c_str());
            RF_LOG("%s: %s (%d files, %.1f MB)%s%s", ok ? "Wrote" : "FAILED", out.c_str(), rep.files, rep.bytes / 1048576.0,
                   rep.error.empty() ? "" : " - ", rep.error.c_str());
            return ok ? 0 : 1;
        }
    }
    {
        std::string lp = pref() + "refract.log";
        if (std::FILE* f = std::fopen(lp.c_str(), "w")) rf::logFile() = f;
        RF_LOG("Refract %s | log: %s", "0.1", lp.c_str());
        rf::installCrashHandler();
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) { RF_LOG("SDL_Init: %s", SDL_GetError()); return 1; }
    const SDL_WindowFlags baseFlags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    // Vulkan by default (MoltenVK on macOS); OpenGL 4.1 when asked for or when Vulkan is unavailable.
    if (argRenderer != "gl" && argRenderer != "opengl") {
        rhi::prepareVulkanLoader();
        A.win = SDL_CreateWindow("Refract", argW, argH, baseFlags | SDL_WINDOW_VULKAN);
        if (A.win) {
            std::string err;
            A.dev = rhi::createVulkanDevice(A.win, argValidate, err);
            if (!A.dev) {
                RF_LOG("Vulkan unavailable (%s) - falling back to OpenGL", err.c_str());
                SDL_DestroyWindow(A.win); A.win = nullptr;
            }
        } else RF_LOG("Vulkan window: %s - falling back to OpenGL", SDL_GetError());
    }
    if (!A.dev) {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        A.win = SDL_CreateWindow("Refract", argW, argH, baseFlags | SDL_WINDOW_OPENGL);
        if (!A.win) { RF_LOG("window: %s", SDL_GetError()); return 1; }
        A.dev = rhi::createGLDevice(A.win);
        if (!A.dev) {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Refract", "Refract needs a GPU with Vulkan 1.1 (or MoltenVK) or OpenGL 4.1.", A.win);
            return 1;
        }
    }
    rhi::setDevice(A.dev);
    RF_LOG("renderer: %s", A.dev->description());

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    styleUI();
    A.dev->imguiInit(A.win);

    A.prefDir = pref();
    A.settings.load(A.prefDir + "settings.txt");
    applyWindowSettings();
    if (!argImport.empty()) {
        startImport(argImport, A.import, A.importThread);
        if (A.importThread.joinable()) A.importThread.join();
        RF_LOG("import: %s", A.import.getMessage().c_str());
        if (A.import.failed) return 2;
    }
    A.gameRoot = argRoot.empty() ? loadSavedGameRoot() : argRoot;
    mountGame();
    for (auto& m : argMounts) { auto mm = mountDirectory(m); if (mm) A.vfs.add(std::move(mm), "extra"); }
    A.ms = new MaterialSystem(A.vfs);
    A.ms->init();
    A.game = new Game(A.vfs, *A.ms);
    A.game->settings = &A.settings;
    A.game->initRender();
    A.net = std::make_unique<net::Session>(*A.game, A.vfs);
    A.net->loadColors(A.prefDir + "coop_colors.txt");
    A.net->loadMap = coopLoadMap;
    A.net->onFailure = [](const std::string& m) {
        A.status = m; A.consoleLog.push_back(m); RF_LOG("NETFAIL %s", m.c_str());
        if (A.script.empty() && (A.screen == Screen::Playing || A.screen == Screen::Paused)) A.coopDropToMenu = true;
    };
    A.net->setSim(argSim);
    scriptConsoleHook() = [](const std::string& c) { consoleExec(c); };   // VScript SendToConsole (safe subset)

    if (!argScript.empty()) {
        std::ifstream f(argScript); std::string line;
        while (std::getline(f, line)) A.script.push_back(line);
        A.settings.vsync = false; A.dev->setVsync(false);
    }
    if (argHostPort && !argRelay.empty()) { A.pendingRelay = argRelay; A.pendingCode = argCode; }
    else if (argHostPort) A.pendingHostPort = argHostPort;   // host as soon as a map has loaded (--map, a script, or the menu)
    if (!argMap.empty()) startMap(argMap);
    else if (A.script.empty() && !A.gameRoot.empty() && argConnect.empty() && argRelay.empty()) enterMenu();
    if (!argRelay.empty() && !argHostPort) { std::string m; coopJoin("", argRelay, argCode, m); RF_LOG("NET %s", m.c_str()); A.status = m; }
    else if (!argConnect.empty()) { std::string m; coopJoin(argConnect, "", "", m); RF_LOG("NET %s", m.c_str()); A.status = m; }
    A.menu.coopPanel = [] { coopUI(false); };

    uint64_t last = SDL_GetPerformanceCounter();
    float acc = 0;
    const float dt = 1.f / 120.f;
    Input held;
    float mdx = 0, mdy = 0; bool clickBlue = false, clickOrange = false;
    while (A.running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_QUIT) A.running = false;
            if (A.screen == Screen::Playing && A.consoleOpen) {
                if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && (e.key.key == SDLK_GRAVE || e.key.key == SDLK_ESCAPE)) {
                    A.consoleOpen = false; SDL_SetWindowRelativeMouseMode(A.win, true);
                }
            } else if (A.screen == Screen::Playing) {
                if (e.type == SDL_EVENT_MOUSE_MOTION) { mdx += e.motion.xrel; mdy += e.motion.yrel; }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) { if (e.button.button == SDL_BUTTON_LEFT) clickBlue = true; if (e.button.button == SDL_BUTTON_RIGHT) clickOrange = true; }
                if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                    if (e.key.key == SDLK_ESCAPE) { A.screen = Screen::Paused; SDL_SetWindowRelativeMouseMode(A.win, false); }
                    if (e.key.key == SDLK_F1) A.game->noclip = !A.game->noclip;
                    if (e.key.key == SDLK_F2) A.debugOverlay = !A.debugOverlay;
                    if (e.key.key == SDLK_F6) quickSave("quick");
                    if (e.key.key == SDLK_GRAVE) { A.consoleOpen = !A.consoleOpen; SDL_SetWindowRelativeMouseMode(A.win, !A.consoleOpen); }
                    if (e.key.key == SDLK_F3) {
                        // copy a command that puts the real game's camera at exactly this spot (for 1:1 comparisons)
                        Vec3 o = A.game->eye(); char b[160];
                        std::snprintf(b, sizeof b, "setpos %.6f %.6f %.6f;setang %.6f %.6f 0", o.x, o.y, o.z, A.game->pitch, A.game->yaw);
                        SDL_SetClipboardText(b);
                        A.game->lastMessage = "Position copied for the game console"; A.game->messageTime = 1.5f;
                    }
                    if (e.key.key == SDLK_F9) loadSave("quick");
                    if (e.key.key == SDLK_Q && A.net) A.net->pingFromView();
                }
            } else if (A.screen == Screen::Paused && e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) {
                A.screen = Screen::Playing; SDL_SetWindowRelativeMouseMode(A.win, true);
            }
        }
        uint64_t now = SDL_GetPerformanceCounter();
        float frame = std::min(0.1f, (float)(now - last) / SDL_GetPerformanceFrequency());
        last = now;
        if (A.net) A.net->pump();
        if (A.coopDropToMenu) { A.coopDropToMenu = false; if (A.screen == Screen::Playing || A.screen == Screen::Paused) enterMenu(); }

        if (A.screen == Screen::Playing) {
            const bool* k = SDL_GetKeyboardState(nullptr);
            if (A.consoleOpen) k = nullptr;
            static const bool none[SDL_SCANCODE_COUNT] = {};
            if (!k) k = none;
            held.fwd = k[SDL_SCANCODE_W]; held.back = k[SDL_SCANCODE_S]; held.left = k[SDL_SCANCODE_A]; held.right = k[SDL_SCANCODE_D];
            held.jump = k[SDL_SCANCODE_SPACE]; held.duck = k[SDL_SCANCODE_LCTRL] || k[SDL_SCANCODE_RCTRL]; held.use = k[SDL_SCANCODE_E];
            if (!A.script.empty() && !(A.net && A.net->active())) { acc = dt; }   // scripted: exactly one tick per frame, deterministic (real time once networked)
            else acc += frame;
            bool first = true;
            while (acc >= dt) {
                Input in = held;
                if (first) { in.mouseDX = mdx; in.mouseDY = mdy; in.fireBlue = clickBlue; in.fireOrange = clickOrange; first = false; }
                if (!A.script.empty()) runScript(in);
                if (A.net && A.net->isClient()) { if (A.net->clientPlaying()) A.net->clientTick(in, dt); }   // co-op client: predicted, no authority
                else { if (A.net) A.net->hostPre(dt); A.game->tick(in, dt); if (A.net) A.net->hostPost(dt); }
                acc -= dt;
            }
            if (!first) { mdx = mdy = 0; clickBlue = clickOrange = false; }
            if (!(A.net && A.net->isClient()) && !A.game->pendingLevel.empty()) {
                // level transition: keep view + velocity, re-place relative to the shared landmark
                std::string from = A.game->mapName, to = A.game->pendingLevel, lm = A.game->pendingLandmark;
                Vec3 off = A.game->landmarkOffset, vel = A.game->velocity;
                float p = A.game->pitch, y = A.game->yaw;
                if (startMap(to)) {
                    A.game->applyLandmark(lm, off);
                    A.game->velocity = vel; A.game->pitch = p; A.game->yaw = y;
                    if (A.menuReady) A.menu.onLevelChange(from, to);
                    quickSave("autosave");
                } else A.game->pendingLevel.clear();
            }
        } else if (A.screen == Screen::Menu && A.menuBgLoaded) {
            // slow drift of the background camera
            Input in; in.mouseDX = -(1.5f * frame) / (0.022f * std::max(0.1f, A.settings.sensitivity));
            A.game->tick(in, frame);
            if (!A.script.empty()) runScript(in);
        } else if (!A.script.empty()) { Input in; runScript(in); }

        if (Audio* au = A.game->audio()) { au->setPaused(A.screen == Screen::Paused); au->update(frame); }   // pause menu pauses sound
        if (A.noRender) { SDL_Delay(1); continue; }   // --norender: headless net tests
        int w, h; SDL_GetWindowSizeInPixels(A.win, &w, &h);
        if (w <= 0 || h <= 0 || !A.dev->beginFrame(w, h)) { SDL_Delay(10); continue; }
        if (A.screen == Screen::Launcher || (A.screen == Screen::Menu && !A.menuBgLoaded)) { static const float bg[4] = {0.05f, 0.06f, 0.07f, 1}; A.dev->beginPass(nullptr, bg, false); }
        else A.game->render(w, h);   // ends inside the window pass

        A.dev->imguiNewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        if (A.screen == Screen::Launcher) launcherUI();
        else if (A.screen == Screen::Menu) {
            A.menu.draw(frame, settingsUI);
            switch (A.menu.action) {
                case MainMenu::Action::PlayMap: {
                    // "Continue" resumes the newest save on that map when there is one
                    std::string best; std::filesystem::file_time_type bt{};
                    for (const char* n : {"quick", "autosave"}) {
                        std::string m, p = savePath(n); std::error_code ec;
                        if (Game::readSaveMap(p, m) && m == A.menu.mapToPlay && A.menu.progress.data.lastMap == m) {
                            auto t = std::filesystem::last_write_time(p, ec);
                            if (!ec && (best.empty() || t > bt)) { best = n; bt = t; }
                        }
                    }
                    if (!best.empty() && A.menu.action == MainMenu::Action::PlayMap && A.menu.continuing) loadSave(best);
                    else requestMap(A.menu.mapToPlay);
                    break;
                }
                case MainMenu::Action::OpenGameFiles: A.game->unload(); A.menuBgLoaded = false; A.screen = Screen::Launcher; break;
                case MainMenu::Action::Quit: A.running = false; break;
                default: break;
            }
        }
        else { hudUI(); consoleUI(); if (A.screen == Screen::Paused) pauseUI(); }
        if (!A.pendingMap.empty()) loadingUI();
        ImGui::Render();
        A.dev->imguiRender(ImGui::GetDrawData());
        A.dev->endFrame();
        if (!A.pendingMap.empty() && --A.loadingFrames <= 0) {
            std::string m = A.pendingMap; A.pendingMap.clear();
            if (!startMap(m) && A.screen != Screen::Launcher) enterMenu();
        }
    }
    if (A.importThread.joinable()) { A.import.cancel = true; A.importThread.join(); }
    A.dev->waitIdle();
    delete A.game; delete A.ms;
    A.dev->imguiShutdown(); ImGui_ImplSDL3_Shutdown(); ImGui::DestroyContext();
    delete A.dev; rhi::setDevice(nullptr);
    SDL_DestroyWindow(A.win); SDL_Quit();
    return 0;
}
