// Standalone test for launcher/progress. Synthetic files only.
#include "launcher/progress.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace rf;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { ++g_fail; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void writeFile(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << s;
}
static std::string utf16le(const std::string& ascii) {
    std::string o = "\xFF\xFE";
    for (unsigned char c : ascii) { o += (char)c; o += '\0'; }
    return o;
}

int main() {
    fs::path root = fs::temp_directory_path() / "rf_progress_test";
    fs::remove_all(root);
    writeFile(root / "cfg/chapter1.cfg", "// first\r\nmap sp_x_one\r\n");
    writeFile(root / "cfg/chapter2.cfg", "echo \"hi\"; map \"sp_y_two\" // go\r\nmaxplayers 1\r\n");
    writeFile(root / "cfg/chapter3.cfg", "//map nope\nsv_cheats 0\nMAP sp_y_three\n");
    writeFile(root / "cfg/chapter10.cfg", "map sp_z_ten\n");
    writeFile(root / "cfg/chapter1_coop.cfg", "map mp_coop_start\n");
    writeFile(root / "cfg/other.cfg", "map nothing\n");
    writeFile(root / "resource/portal2_english.txt", utf16le(
        "\"lang\"\r\n{\r\n\"Language\" \"English\"\r\n\"Tokens\"\r\n{\r\n"
        "\"PORTAL2_Chapter1_Title\" \"CHAPTER 1\"\r\n"
        "\"portal2_chapter1_subtitle\" \"The Courtesy Call\"\r\n"
        "\"portal2_Chapter2_Title\" \"CHAPTER 2\"\r\n}\r\n}\r\n"));
    writeFile(root / "materials/vgui/chapters/chapter1.vtf", "x");
    for (const char* m : {"sp_x_one", "sp_y_two", "sp_y_three", "sp_z_ten", "sp_extra"})
        writeFile(root / (std::string("maps/") + m + ".bsp"), "dummy");
    // sp_z_ten (chapter10) intentionally has start map but test numeric sort: 10 after 3.

    Vfs vfs;
    vfs.add(mountDirectory(root.string()), "test");

    CHECK(parseChapterCfgMap("map a\n") == "a");
    CHECK(parseChapterCfgMap("// map a\n") == "");
    CHECK(parseChapterCfgMap("map \"maps/Foo.bsp\"") == "foo");

    auto ch = discoverChapters(vfs);
    CHECK(ch.size() == 4);
    if (ch.size() == 4) {
        CHECK(ch[0].number == 1 && ch[0].startMap == "sp_x_one");
        CHECK(ch[1].number == 2 && ch[1].startMap == "sp_y_two");
        CHECK(ch[2].number == 3 && ch[2].startMap == "sp_y_three");
        CHECK(ch[3].number == 10 && ch[3].startMap == "sp_z_ten");
        CHECK(ch[0].title == "CHAPTER 1" && ch[0].subtitle == "The Courtesy Call");
        CHECK(ch[1].title == "CHAPTER 2" && ch[1].subtitle.empty());
        CHECK(ch[2].title == "Chapter 3");
        CHECK(ch[0].thumbnailMaterial == "materials/vgui/chapters/chapter1.vtf");
        CHECK(ch[1].thumbnailMaterial.empty());
    }

    // UTF-8 localization works too.
    CHECK(decodeTextToUtf8({0xEF, 0xBB, 0xBF, 'a'}) == "a");
    CHECK(decodeTextToUtf8({'a', 0, 'b', 0}) == "ab");

    // Fresh background
    fs::path pf = root / "save/progress.txt";
    Progress p = Progress::load(pf.string());
    p.setChapters(ch);
    CHECK(p.phase() == MenuPhase::Fresh && p.currentChapter() == 0);
    auto bg = chooseBackground(p, ch, vfs);
    CHECK(bg.map == "sp_x_one" && bg.chapter == 1 && bg.thumbnailMaterial == ch[0].thumbnailMaterial);

    // Transitions
    p.onMapStarted("sp_x_one");
    CHECK(p.phase() == MenuPhase::InProgress && p.currentChapter() == 1);
    p.onLevelChange("sp_x_one", "sp_extra");            // non-start map: previous in order is chapter 1 start
    CHECK(p.currentChapter() == 1 && p.data.lastMap == "sp_extra");
    p.onLevelChange("sp_extra", "sp_y_two");
    CHECK(p.currentChapter() == 2 && p.data.furthestChapter == 2 && p.data.furthestMap == "sp_y_two");
    p.onLevelChange("sp_y_two", "sp_y_two_b");
    CHECK(p.chapterOf("sp_y_two_b") == 2 && p.data.furthestMap == "sp_y_two_b");
    p.onMapStarted("sp_x_one");                         // replay earlier chapter
    CHECK(p.currentChapter() == 1 && p.data.furthestChapter == 2 && p.data.furthestMap == "sp_y_two_b");
    CHECK(p.chapterOf("sp_zzz_unknown") == 0);
    p.onMapStarted("custom_map");                       // ignored
    CHECK(p.currentChapter() == 1);
    p.addPlaySeconds(12.5);
    bg = chooseBackground(p, ch, vfs);
    CHECK(bg.map == "sp_y_two" && bg.chapter == 2);

    // Persistence
    CHECK(p.save());
    CHECK(!fs::exists(pf.string() + ".tmp"));
    Progress q = Progress::load(pf.string());
    CHECK(q.data.chapter == 1 && q.data.lastMap == "custom_map");
    CHECK(q.data.furthestChapter == 2 && q.data.furthestMap == "sp_y_two_b");
    CHECK(q.data.learnedOrder == p.data.learnedOrder);
    CHECK(q.data.playSeconds > 12.49 && q.data.playSeconds < 12.51);
    CHECK(!q.data.completed);
    q.setChapters(ch);
    CHECK(q.phase() == MenuPhase::InProgress);

    // Completion
    q.onCampaignFinished();
    CHECK(q.phase() == MenuPhase::Completed);
    bg = chooseBackground(q, ch, vfs);
    CHECK(bg.map == "sp_z_ten" && bg.chapter == 10);
    CHECK(q.save());
    Progress r = Progress::load(pf.string());
    CHECK(r.data.completed && r.phase() == MenuPhase::Completed);

    // Corrupt/missing file -> fresh
    writeFile(root / "bad.txt", "garbage\n=\nchapter=-4\n");
    Progress b = Progress::load((root / "bad.txt").string());
    CHECK(b.phase() == MenuPhase::Fresh);
    CHECK(Progress::load((root / "nope.txt").string()).phase() == MenuPhase::Fresh);

    // Missing start map falls back to earlier installed chapter
    fs::remove(root / "maps/sp_z_ten.bsp");
    Vfs vfs2;
    vfs2.add(mountDirectory(root.string()), "test");
    bg = chooseBackground(q, ch, vfs2);
    CHECK(bg.map == "sp_y_three" && bg.chapter == 3);

    // Act prefix heuristic
    std::vector<ChapterInfo> acts(3);
    acts[0].number = 1; acts[0].startMap = "sp_a1_intro1";
    acts[1].number = 2; acts[1].startMap = "sp_a2_laser_intro";
    acts[2].number = 3; acts[2].startMap = "sp_a2_bridge_intro";
    Progress h; h.setChapters(acts);
    CHECK(h.chapterOf("sp_a1_wakeup") == 1);
    CHECK(h.chapterOf("sp_a2_column_blocker") == 3);   // last act-2 start <= name
    CHECK(h.chapterOf("sp_a2_aaa") == 2);              // none <= -> first of act

    fs::remove_all(root);
    std::printf(g_fail ? "FAILED (%d)\n" : "all progress tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
