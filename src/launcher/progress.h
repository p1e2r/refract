#pragma once
// Campaign chapter discovery (from the user's own cfg/chapterN.cfg + localization files),
// persistent campaign progress, and menu-background selection. Clean-room, MIT.
#include "core/vfs.h"

#include <string>
#include <vector>

namespace rf {

struct ChapterInfo {
    int number = 0;                  // 1-based, from cfg/chapter<N>.cfg
    std::string startMap;            // map name without "maps/" or ".bsp" (lowercase as written in cfg)
    std::string title;               // localized portal2_Chapter<N>_Title, or "Chapter N" if missing
    std::string subtitle;            // localized portal2_Chapter<N>_Subtitle, may be empty
    std::string thumbnailMaterial;   // "materials/vgui/chapters/chapter<N>.vtf" if it exists, else empty
};

// Decodes UTF-16LE/BE (BOM or NUL-heuristic) or UTF-8 (optional BOM) bytes to UTF-8.
std::string decodeTextToUtf8(const Bytes& data);
// Extracts the map name from the content of a chapter cfg ("" if none). Tolerates comments, quotes, CRLF, extra commands.
std::string parseChapterCfgMap(const std::string& cfgText);
// Reads all cfg/chapter<N>.cfg (single-player only), sorted numerically by N.
std::vector<ChapterInfo> discoverChapters(Vfs& vfs);

struct CampaignProgress {
    int chapter = 0;                 // current chapter, 1-based, 0 = never played
    std::string lastMap;
    std::string furthestMap;
    int furthestChapter = 0;
    bool completed = false;
    std::vector<std::string> learnedOrder;   // maps in the order the player actually reached them
    double playSeconds = 0;
};

enum class MenuPhase { Fresh, InProgress, Completed };

class Progress {
public:
    CampaignProgress data;

    // Loads from a key=value file; a missing/corrupt file yields default (Fresh) progress remembering the path.
    static Progress load(const std::string& path);
    // Atomic write (temp file + rename) to the path given at load()/setPath(). Returns success.
    bool save() const;
    void setPath(const std::string& p) { path_ = p; }
    const std::string& path() const { return path_; }

    // Chapter table used to resolve maps to chapters (call after discoverChapters()).
    void setChapters(std::vector<ChapterInfo> chapters) { chapters_ = std::move(chapters); }
    const std::vector<ChapterInfo>& chapters() const { return chapters_; }

    // Chapter (1-based) for a map: start map -> its chapter; else chapter of the previous map
    // in the learned order; else act-prefix heuristic (sp_aN). 0 if unknown.
    int chapterOf(const std::string& map) const;

    void onMapStarted(const std::string& map);
    void onLevelChange(const std::string& from, const std::string& to);   // also calls onMapStarted(to)
    void onCampaignFinished();
    void addPlaySeconds(double s) { if (s > 0) data.playSeconds += s; }

    MenuPhase phase() const;
    int currentChapter() const { return data.chapter; }

private:
    std::string path_;
    std::vector<ChapterInfo> chapters_;
};

struct MenuBackground {
    std::string map;                 // map to render live behind the menu ("" if none usable)
    std::string thumbnailMaterial;   // fallback image
    int chapter = 0;
};

MenuBackground chooseBackground(const Progress& progress, const std::vector<ChapterInfo>& chapters, Vfs& vfs);

} // namespace rf
