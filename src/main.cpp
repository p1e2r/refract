// Refract — clean-room engine that plays Portal 2 maps from YOUR OWN game files.
// MIT License. Not affiliated with Valve.
#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include "render/gl.h"
#include "core/vfs.h"
#include "core/log.h"
#include "render/materials.h"
#include "game/game.h"
#include "launcher/importer.h"
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_opengl3.h"
#include "miniz.h"
#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <map>

using namespace rf;

namespace {

enum class Screen { Launcher, Playing, Paused };

struct App {
    SDL_Window* win = nullptr;
    SDL_GLContext gl = nullptr;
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
    // autotest
    std::vector<std::string> script; size_t scriptPos = 0; int waitFrames = 0; int holdFwd = 0;
    bool headlessExit = false;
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
    SDL_GL_SetSwapInterval(A.settings.vsync ? 1 : 0);
}

bool startMap(const std::string& name) {
    std::string err;
    if (!A.game->loadMap(name, err)) { A.status = "Failed to load " + name + ": " + err; RF_LOG("%s", A.status.c_str()); return false; }
    A.screen = Screen::Playing;
    SDL_SetWindowRelativeMouseMode(A.win, A.script.empty());
    return true;
}

void saveScreenshot(const std::string& path) {
    int w, h; SDL_GetWindowSizeInPixels(A.win, &w, &h);
    std::vector<uint8_t> px((size_t)w * h * 4), flip(px.size());
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    for (int y = 0; y < h; y++) std::memcpy(&flip[(size_t)y * w * 4], &px[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
    size_t len = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(flip.data(), w, h, 4, &len);
    if (png) { std::ofstream(path, std::ios::binary).write((const char*)png, len); mz_free(png); RF_LOG("screenshot: %s", path.c_str()); }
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
    if (A.gameRoot.empty()) ImGui::TextWrapped("No game files yet. Zip your Portal 2 install folder (Steam > Portal 2 > Manage > Browse local files, then zip the \"Portal 2\" folder - Mac or Windows) and import it, or pick the folder directly.");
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
        if (!A.import.failed) { A.gameRoot = loadSavedGameRoot(); mountGame(); }
        A.import.done = false;
    }
    ImGui::SeparatorText("Settings");
    settingsUI();
    ImGui::SeparatorText("Controls");
    ImGui::TextDisabled("WASD move, Space jump, Ctrl crouch, Mouse look\nLMB blue portal, RMB orange portal\nEsc menu, F1 noclip, F2 debug overlay");
    if (!A.status.empty()) { ImGui::Spacing(); ImGui::TextWrapped("%s", A.status.c_str()); }
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("right", {0, 0}, ImGuiChildFlags_None);
    ImGui::SeparatorText("Maps");
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "Filter (e.g. sp_a1, mp_coop)", A.filter, sizeof A.filter);
    ImGui::BeginChild("maplist", {0, -48}, ImGuiChildFlags_Borders);
    std::string flt = A.filter; for (auto& c : flt) c = (char)std::tolower((unsigned char)c);
    for (int i = 0; i < (int)A.maps.size(); i++) {
        if (!flt.empty() && A.maps[i].find(flt) == std::string::npos) continue;
        if (ImGui::Selectable(A.maps[i].c_str(), A.selected == i, ImGuiSelectableFlags_AllowDoubleClick)) {
            A.selected = i;
            if (ImGui::IsMouseDoubleClicked(0)) startMap(A.maps[i]);
        }
    }
    if (A.maps.empty()) ImGui::TextDisabled("Maps appear here after importing your game files.");
    ImGui::EndChild();
    ImGui::BeginDisabled(A.selected < 0 || A.selected >= (int)A.maps.size());
    if (ImGui::Button("PLAY", {-1, 38})) startMap(A.maps[A.selected]);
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
    if (ImGui::Button("Restart map", {-1, 0})) startMap(A.game->mapName);
    if (ImGui::Button("Quit to launcher", {-1, 0})) { A.game->unload(); A.screen = Screen::Launcher; }
    ImGui::SeparatorText("Settings");
    settingsUI();
    ImGui::End();
}

void hudUI() {
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 c{vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f};
    auto col = [](Vec3 v, bool on) { return ImGui::GetColorU32(ImVec4{v.x, v.y, v.z, on ? 1.f : 0.35f}); };
    // split crosshair: left arc = blue, right arc = orange (filled when that portal exists)
    dl->PathArcTo(c, 14, kPi * 0.65f, kPi * 1.35f, 16); dl->PathStroke(col(A.game->portals[0].color, A.game->portals[0].placed), ImDrawFlags_None, 3.0f);
    dl->PathArcTo(c, 14, -kPi * 0.35f, kPi * 0.35f, 16); dl->PathStroke(col(A.game->portals[1].color, A.game->portals[1].placed), ImDrawFlags_None, 3.0f);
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
    }
}

// --------------------------------------------------------------- autotest scripting (for CI / headless checks)
// commands: map <name> | pos x y z | ang pitch yaw | wait N | fwd N | shoot blue|orange | shot file.png | noclip 0|1 | quit
void runScript(Input& in) {
    if (A.waitFrames > 0) { A.waitFrames--; return; }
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
        if (cmd == "noclip") { int v; ss >> v; A.game->noclip = v; continue; }
        if (cmd == "prop") { std::string m; Vec3 o, a; ss >> m >> o.x >> o.y >> o.z >> a.x >> a.y >> a.z; A.game->addDebugProp(m, o, a); continue; }
        if (cmd == "shoot") { std::string w; ss >> w; if (w == "blue") in.fireBlue = true; else in.fireOrange = true; return; }
        if (cmd == "shot") { std::string f; ss >> f; saveScreenshot(f); continue; }
        if (cmd == "print") { Vec3 o = A.game->origin; RF_LOG("STATE pos %.1f %.1f %.1f yaw %.1f pitch %.1f teleports %d blue %d orange %d",
            o.x, o.y, o.z, A.game->yaw, A.game->pitch, A.game->teleports, A.game->portals[0].placed, A.game->portals[1].placed); continue; }
        if (cmd == "quit") { A.running = false; return; }
    }
}

} // namespace

int main(int argc, char** argv) {
    std::string argMap, argRoot, argScript, argImport; std::vector<std::string> argMounts;
    int argW = 1600, argH = 900;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--map") argMap = next();
        else if (a == "--root") argRoot = next();
        else if (a == "--script") argScript = next();
        else if (a == "--import") argImport = next();
        else if (a == "--mount") argMounts.push_back(next());
        else if (a == "--size") { argW = std::atoi(next().c_str()); argH = std::atoi(next().c_str()); }
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) { RF_LOG("SDL_Init: %s", SDL_GetError()); return 1; }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    A.win = SDL_CreateWindow("Refract", argW, argH, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!A.win) { RF_LOG("window: %s", SDL_GetError()); return 1; }
    A.gl = SDL_GL_CreateContext(A.win);
    if (!A.gl) { RF_LOG("GL context: %s", SDL_GetError()); return 1; }
    SDL_GL_MakeCurrent(A.win, A.gl);
    if (!loadGL()) { RF_LOG("OpenGL 4.1 is required"); return 1; }
    int sb = 0; SDL_GL_GetAttribute(SDL_GL_STENCIL_SIZE, &sb); if (sb < 8) RF_LOG("warning: stencil bits = %d, portals need 8", sb);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    styleUI();
    ImGui_ImplSDL3_InitForOpenGL(A.win, A.gl);
    ImGui_ImplOpenGL3_Init("#version 410 core");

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

    if (!argScript.empty()) {
        std::ifstream f(argScript); std::string line;
        while (std::getline(f, line)) A.script.push_back(line);
        A.settings.vsync = false; SDL_GL_SetSwapInterval(0);
    }
    if (!argMap.empty()) startMap(argMap);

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
            if (A.screen == Screen::Playing) {
                if (e.type == SDL_EVENT_MOUSE_MOTION) { mdx += e.motion.xrel; mdy += e.motion.yrel; }
                if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) { if (e.button.button == SDL_BUTTON_LEFT) clickBlue = true; if (e.button.button == SDL_BUTTON_RIGHT) clickOrange = true; }
                if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                    if (e.key.key == SDLK_ESCAPE) { A.screen = Screen::Paused; SDL_SetWindowRelativeMouseMode(A.win, false); }
                    if (e.key.key == SDLK_F1) A.game->noclip = !A.game->noclip;
                    if (e.key.key == SDLK_F2) A.debugOverlay = !A.debugOverlay;
                }
            } else if (A.screen == Screen::Paused && e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) {
                A.screen = Screen::Playing; SDL_SetWindowRelativeMouseMode(A.win, true);
            }
        }
        uint64_t now = SDL_GetPerformanceCounter();
        float frame = std::min(0.1f, (float)(now - last) / SDL_GetPerformanceFrequency());
        last = now;

        if (A.screen == Screen::Playing) {
            const bool* k = SDL_GetKeyboardState(nullptr);
            held.fwd = k[SDL_SCANCODE_W]; held.back = k[SDL_SCANCODE_S]; held.left = k[SDL_SCANCODE_A]; held.right = k[SDL_SCANCODE_D];
            held.jump = k[SDL_SCANCODE_SPACE]; held.duck = k[SDL_SCANCODE_LCTRL] || k[SDL_SCANCODE_RCTRL]; held.use = k[SDL_SCANCODE_E];
            if (!A.script.empty()) { acc = dt; }   // scripted: exactly one tick per frame, deterministic
            else acc += frame;
            bool first = true;
            while (acc >= dt) {
                Input in = held;
                if (first) { in.mouseDX = mdx; in.mouseDY = mdy; in.fireBlue = clickBlue; in.fireOrange = clickOrange; first = false; }
                if (!A.script.empty()) runScript(in);
                A.game->tick(in, dt);
                acc -= dt;
            }
            if (!first) { mdx = mdy = 0; clickBlue = clickOrange = false; }
        } else if (!A.script.empty()) { Input in; runScript(in); }

        int w, h; SDL_GetWindowSizeInPixels(A.win, &w, &h);
        if (A.screen == Screen::Launcher) { glViewport(0, 0, w, h); glClearColor(0.05f, 0.06f, 0.07f, 1); glClear(GL_COLOR_BUFFER_BIT); }
        else A.game->render(w, h);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        if (A.screen == Screen::Launcher) launcherUI();
        else { hudUI(); if (A.screen == Screen::Paused) pauseUI(); }
        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(A.win);
    }
    if (A.importThread.joinable()) { A.import.cancel = true; A.importThread.join(); }
    delete A.game; delete A.ms;
    ImGui_ImplOpenGL3_Shutdown(); ImGui_ImplSDL3_Shutdown(); ImGui::DestroyContext();
    SDL_GL_DestroyContext(A.gl); SDL_DestroyWindow(A.win); SDL_Quit();
    return 0;
}
