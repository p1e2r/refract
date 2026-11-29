// Closed caption box (ImGui) - clean-room implementation, MIT.
// A bottom-centre translucent panel like the game's caption box: word-wrapped styled runs, newest at the bottom,
// a few lines at most, fading in/out, the box height easing to its content.
#include "scenes/scene_entities.h"
#include "imgui.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace rf {

namespace {
ImFont* gRegular = nullptr;
ImFont* gBold = nullptr;
bool gFontsTried = false;

// System UI fonts only (never game assets); the ImGui default font is the fallback.
void loadFonts() {
    if (gFontsTried) return;
    gFontsTried = true;
    ImGuiIO& io = ImGui::GetIO();
    if (!(io.BackendFlags & ImGuiBackendFlags_RendererHasTextures)) return;   // atlas locked mid-frame otherwise
    const char* regular[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                             "/usr/share/fonts/dejavu/DejaVuSans.ttf", "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                             "C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\arial.ttf",
                             "/System/Library/Fonts/Supplemental/Arial.ttf", "/Library/Fonts/Arial.ttf",
                             "/System/Library/Fonts/Helvetica.ttc"};
    const char* bold[] = {"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
                          "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
                          "C:\\Windows\\Fonts\\segoeuib.ttf", "C:\\Windows\\Fonts\\arialbd.ttf",
                          "/System/Library/Fonts/Supplemental/Arial Bold.ttf", "/Library/Fonts/Arial Bold.ttf"};
    std::error_code ec;
    for (const char* p : regular) if (std::filesystem::exists(p, ec)) { gRegular = io.Fonts->AddFontFromFileTTF(p, 20.f); if (gRegular) break; }
    for (const char* p : bold) if (std::filesystem::exists(p, ec)) { gBold = io.Fonts->AddFontFromFileTTF(p, 20.f); if (gBold) break; }
}

struct Seg { std::string text; ImU32 col; bool bold, italic; float x, w; float alpha; };
struct Line { std::vector<Seg> segs; float w = 0; };

float gBoxH = 0, gBoxA = 0;
} // namespace

void drawCaptions(int mode) {
    if (!ImGui::GetCurrentContext()) return;
    loadFonts();
    const CaptionQueue& q = captionQueue();
    ImGuiViewport* vp = ImGui::GetMainViewport();
    const float W = vp->Size.x, H = vp->Size.y;
    const float fs = std::clamp(H * 0.026f, 13.f, 44.f);
    ImFont* reg = gRegular ? gRegular : ImGui::GetFont();
    ImFont* bol = gBold ? gBold : reg;
    const float boxW = std::min(W * 0.62f, fs * 42.f), pad = fs * 0.6f, wrapW = boxW - pad * 2;
    const float lineH = fs * 1.22f;
    const int maxLines = 3;

    // Build wrapped lines from the visible captions (oldest first)
    std::vector<std::vector<Line>> groups;   // one entry per caption (so old captions drop whole)
    std::vector<Line> lines;
    float maxA = 0;
    for (const auto& it : q.items()) {
        if (mode <= 0 || it.startIn > 0) continue;
        if (it.markup.sfx && mode < 2) continue;
        float a = std::min(1.f, it.age / 0.2f) * std::min(1.f, it.life / 0.45f);
        a = std::clamp(a, 0.f, 1.f);
        maxA = std::max(maxA, a);
        lines.clear();
        lines.emplace_back();
        float x = 0;
        for (const CaptionRun& r : it.markup.runs) {
            if (r.lineBreak) { lines.emplace_back(); x = 0; continue; }
            ImFont* f = r.bold ? bol : reg;
            ImU32 col = IM_COL32(r.r, r.g, r.b, 255);
            // split into words keeping trailing spaces so wrapping happens between words
            size_t i = 0;
            while (i < r.text.size()) {
                size_t j = r.text.find(' ', i);
                j = j == std::string::npos ? r.text.size() : j + 1;
                std::string word = r.text.substr(i, j - i);
                i = j;
                std::string trimmed = word; while (!trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();
                float ww = f->CalcTextSizeA(fs, FLT_MAX, 0, word.c_str()).x;
                float tw = f->CalcTextSizeA(fs, FLT_MAX, 0, trimmed.c_str()).x;
                if (x > 0 && x + tw > wrapW) { lines.emplace_back(); x = 0; if (trimmed.empty()) continue; }
                Seg s{word, col, r.bold, r.italic, x, ww, a};
                lines.back().segs.push_back(s);
                x += ww;
                lines.back().w = x;
            }
        }
        lines.erase(std::remove_if(lines.begin(), lines.end(), [](const Line& l) { return l.segs.empty(); }), lines.end());
        if (!lines.empty()) groups.push_back(lines);
    }
    auto countLines = [&] { size_t n = 0; for (auto& g : groups) n += g.size(); return n; };
    while (groups.size() > 1 && countLines() > (size_t)maxLines) groups.erase(groups.begin());   // oldest captions first
    lines.clear();
    for (auto& g : groups) lines.insert(lines.end(), g.begin(), g.end());
    if ((int)lines.size() > maxLines) lines.erase(lines.begin(), lines.end() - maxLines);   // a single long caption

    float dt = ImGui::GetIO().DeltaTime;
    float targetH = lines.empty() ? 0 : lines.size() * lineH + pad * 1.4f;
    float k = 1.f - std::exp(-dt * 12.f);
    if (targetH > gBoxH) gBoxH = gBoxH < 1 ? targetH : gBoxH + (targetH - gBoxH) * k;
    else gBoxH += (targetH - gBoxH) * k;
    gBoxA += ((lines.empty() ? 0.f : maxA) - gBoxA) * (1.f - std::exp(-dt * 10.f));
    if (gBoxH < 1.f || gBoxA < 0.01f) { if (lines.empty()) { gBoxH = 0; gBoxA = 0; } return; }

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImVec2 bmin{vp->Pos.x + (W - boxW) * 0.5f, vp->Pos.y + H * 0.9f - gBoxH};
    ImVec2 bmax{bmin.x + boxW, vp->Pos.y + H * 0.9f};
    dl->AddRectFilled(bmin, bmax, IM_COL32(0, 0, 0, (int)(150 * gBoxA)), fs * 0.35f);
    dl->PushClipRect(bmin, bmax, true);
    float y = bmax.y - pad * 0.7f - lines.size() * lineH;
    for (const Line& l : lines) {
        float x0 = bmin.x + (boxW - l.w) * 0.5f;   // centred lines
        for (const Seg& s : l.segs) {
            ImU32 col = (s.col & 0x00FFFFFF) | ((ImU32)(255 * s.alpha * gBoxA) << 24);
            ImU32 shadow = IM_COL32(0, 0, 0, (int)(200 * s.alpha * gBoxA));
            ImFont* f = s.bold ? bol : reg;
            ImVec2 p{x0 + s.x, y + (lineH - fs) * 0.5f};
            int v0 = dl->VtxBuffer.Size;
            dl->AddText(f, fs, {p.x + 1.5f, p.y + 1.5f}, shadow, s.text.c_str());
            dl->AddText(f, fs, p, col, s.text.c_str());
            if (s.bold && !gBold) dl->AddText(f, fs, {p.x + 1.f, p.y}, col, s.text.c_str());   // faux bold
            if (s.italic) {   // shear the glyph quads
                float base = p.y + fs;
                for (int v = v0; v < dl->VtxBuffer.Size; v++) dl->VtxBuffer[v].pos.x += (base - dl->VtxBuffer[v].pos.y) * 0.2f;
            }
        }
        y += lineH;
    }
    dl->PopClipRect();
}

} // namespace rf
