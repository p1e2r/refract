// Scenes + closed captions tests. Data comes from tools/make_test_scenes.py (invented placeholder content only).
// usage: test_scenes SCENES_DIR   (the OUTDIR given to make_test_scenes.py, VSIF v2)  [SCENES_DIR_V3]
#include "core/vfs.h"
#include "game/entities.h"
#include "scenes/captions.h"
#include "scenes/scene_player.h"
#include "scenes/scenes_image.h"
#include "scenes/vcd.h"
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
using namespace rf;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static bool near(float a, float b, float e = 1e-3f) { return std::fabs(a - b) <= e; }

static std::vector<uint8_t> readFile(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static void testImage(const std::string& dir, int version) {
    SceneImage img;
    std::string err;
    CHECK(img.load(readFile(dir + "/scenes/scenes.image"), &err));
    CHECK(img.version() == version);
    CHECK(img.numScenes() == 3);
    // lookup: any case / separator / with or without the scenes/ prefix
    CHECK(img.find("scenes/rftest/intro.vcd"));
    CHECK(img.find("SCENES\\RFTest\\Intro.vcd"));
    CHECK(img.find("rftest/intro"));
    CHECK(!img.find("scenes/rftest/missing.vcd"));
    CHECK(img.findCrc(crc32(std::string("scenes\\rftest\\intro.vcd"))) == img.find("scenes/rftest/intro.vcd"));
    SceneSummary sum;
    CHECK(img.summary(*img.find("scenes/rftest/intro.vcd"), sum));
    CHECK(sum.msecs == 4100);
    CHECK(sum.sounds.size() == 2 && sum.sounds[0] == "RFTest.Line1" && sum.sounds[1] == "RFTest.Line2");

    Scene sc;
    CHECK(img.loadScene("scenes/rftest/intro.vcd", sc, &err));
    CHECK(sc.actors.size() == 2);
    CHECK(sc.actors[0].name == "narrator");
    auto flat = sc.flatten();
    CHECK(flat.size() == 5);
    int speaks = 0, trig = 0;
    for (auto& r : flat) {
        if (r.ev->type == SceneEventType::Speak) { speaks++; CHECK(*r.actor == "narrator"); }
        if (r.ev->type == SceneEventType::FireTrigger) { trig++; CHECK(*r.actor == "lamp"); }
    }
    CHECK(speaks == 2 && trig == 2);
    CHECK(near(flat[0].ev->start, 0.2f) || near(flat[0].ev->start, 0.5f));
    CHECK(near(sc.duration(), 4.1f));
    CHECK(flat.front().ev->start <= flat.back().ev->start);   // start-time order

    Scene lp;
    CHECK(img.loadScene("rftest/looper.vcd", lp, &err));
    CHECK(lp.events.size() == 1 && lp.events[0].type == SceneEventType::Loop && lp.events[0].loopCount == 2);

    // truncated / corrupt images must fail cleanly, never crash
    auto raw = readFile(dir + "/scenes/scenes.image");
    for (size_t cut : {size_t(0), size_t(10), size_t(19), raw.size() / 2, raw.size() - 5}) {
        SceneImage b;
        std::vector<uint8_t> t(raw.begin(), raw.begin() + cut);
        if (b.load(t)) { Scene s; for (auto* e = b.find("rftest/intro"); e;) { b.loadScene("rftest/intro", s); break; } }
    }
    auto bad = raw; bad[0] = 'X';
    SceneImage b2; CHECK(!b2.load(bad));
    auto bad2 = raw; bad2[4] = 9;
    SceneImage b3; CHECK(!b3.load(bad2));
    // corrupt compressed payload
    {
        SceneImage b; auto c = raw;
        const SceneImage::Entry* e = img.find("rftest/short.vcd");
        for (int i = 20; i < e->dataLength; i++) c[e->dataOffset + i] ^= 0x5A;
        CHECK(b.load(c));
        Scene s; CHECK(!b.loadScene("rftest/short.vcd", s, &err));
    }
    // garbage bvcd
    uint8_t g[40]; std::memset(g, 0xFF, sizeof g); std::memcpy(g, "bvcd", 4);
    Scene gs; CHECK(!parseBinaryVcd(g, sizeof g, [](int) { return std::string(); }, gs));
    CHECK(!parseBinaryVcd(g, 3, [](int) { return std::string(); }, gs));
}

static void testTextVcd(const std::string& dir) {
    auto raw = readFile(dir + "/scenes/rftest/loose.vcd");
    Scene sc; std::string err;
    CHECK(parseTextVcd(std::string(raw.begin(), raw.end()), sc, &err));
    auto flat = sc.flatten();
    CHECK(flat.size() == 2);
    bool sawSpeak = false, sawTrig = false;
    for (auto& r : flat) {
        if (r.ev->type == SceneEventType::Speak) { sawSpeak = true; CHECK(r.ev->param == "RFTest.Line2"); CHECK(near(r.ev->start, 0.1f) && near(r.ev->end, 1.6f)); CHECK(*r.actor == "narrator"); }
        if (r.ev->type == SceneEventType::FireTrigger) { sawTrig = true; CHECK(r.ev->param == "2"); }
    }
    CHECK(sawSpeak && sawTrig);
    Scene empty; CHECK(!parseTextVcd("", empty));
}

static void testCaptions(const std::string& dir) {
    CaptionDictionary d;
    CHECK(d.loadDat(readFile(dir + "/resource/closecaption_english.dat")));
    std::string t;
    CHECK(d.lookup("RFTest.Line1", t) && t.find("Placeholder line one") != std::string::npos);
    CHECK(d.lookup("rftest.line1", t));        // case-insensitive
    CHECK(d.lookup("RFTEST.LINE2", t));
    CHECK(!d.lookup("RFTest.OnlyInTxt", t));   // not in the compiled file
    CHECK(!d.lookup("nope", t));
    CHECK(d.loadTxt(readFile(dir + "/resource/closecaption_english.txt")));
    CHECK(d.lookup("RFTest.OnlyInTxt", t) && t == "Text-file only placeholder.");
    // truncated .dat
    auto raw = readFile(dir + "/resource/closecaption_english.dat");
    CaptionDictionary b;
    CHECK(!b.loadDat(std::vector<uint8_t>(raw.begin(), raw.begin() + 10)));
    raw.resize(raw.size() / 2); CaptionDictionary c; c.loadDat(raw); c.lookup("RFTest.Line2", t);   // must not crash

    // via the Vfs
    Vfs vfs; vfs.add(mountDirectory(dir), "t");
    CaptionDictionary v;
    CHECK(v.load(vfs, "english"));
    CHECK(v.has("RFTest.Beep") && v.has("RFTest.Delayed"));
    CHECK(!v.load(vfs, "klingon") || v.size() == 0);
}

static void testMarkup() {
    auto m = parseCaptionMarkup("<clr:120,200,255>Blue <b>bold</b> <i>it</i> plain<cr>next <playerclr:1,2,3:9,8,7>pc");
    CHECK(m.runs.size() >= 6);
    CHECK(m.runs[0].text == "Blue " && m.runs[0].r == 120 && m.runs[0].g == 200 && m.runs[0].b == 255 && !m.runs[0].bold);
    CHECK(m.runs[1].text == "bold" && m.runs[1].bold && m.runs[1].r == 120);
    bool sawBreak = false, sawItalic = false, sawPc = false;
    for (auto& r : m.runs) {
        if (r.lineBreak) sawBreak = true;
        if (r.text == "it" && r.italic) sawItalic = true;
        if (r.text == "pc" && r.r == 9 && r.g == 8 && r.b == 7) sawPc = true;
    }
    CHECK(sawBreak && sawItalic && sawPc);
    CHECK(m.plain().find("plain\nnext") != std::string::npos);
    auto s = parseCaptionMarkup("<sfx><norepeat:5><len:2.5><delay:0.75>[beep]");
    CHECK(s.sfx && near(s.noRepeat, 5) && near(s.len, 2.5f) && near(s.delay, 0.75f) && s.plain() == "[beep]");
    auto u = parseCaptionMarkup("a < b and <unclosed");   // stray '<' stays text
    CHECK(u.plain() == "a < b and <unclosed");
    CHECK(parseCaptionMarkup("<b></b>").runs.empty());
    // queue: duration, norepeat, delay
    CaptionQueue q;
    CHECK(q.addText("t.a", "hello", 2.0f));
    CHECK(q.items().size() == 1 && near(q.items()[0].total, 2.0f + q.lingerTime));
    CHECK(!q.addText("t.a", "hello", 2.0f));   // duplicate start within 0.25 s
    q.update(0.5f);
    CHECK(q.addText("t.b", "<norepeat:3>once", 1.0f));
    q.update(1.0f);
    CHECK(!q.addText("t.b", "<norepeat:3>once", 1.0f));
    q.update(3.0f);
    CHECK(q.addText("t.b", "<norepeat:3>once", 1.0f));
    CaptionQueue q2;
    q2.addText("x", "<delay:1>late", 1.0f);
    q2.update(0.5f); CHECK(q2.items().size() == 1 && q2.items()[0].startIn > 0);
    q2.update(0.6f); CHECK(q2.items()[0].startIn <= 0);
    q2.update(10.f); CHECK(q2.items().empty());
    CaptionQueue q3; q3.addText("l", "<len:4>x", 1.0f); CHECK(near(q3.items()[0].total, 4.0f));
}

struct FakeHost {
    SceneHost h;
    struct Snd { std::string name; float t; bool positional; int entity; };
    std::vector<Snd> sounds; std::vector<std::pair<std::string, float>> caps; int stopped = 0; float* clock = nullptr;
    uint32_t next = 1;
    FakeHost(float* c) : clock(c) {
        h.playSound = [this](const std::string& s, int e, bool p, Vec3) { sounds.push_back({s, *clock, p, e}); return next++; };
        h.stopSound = [this](uint32_t) { stopped++; };
        h.caption = [this](const std::string& t, float d) { caps.push_back({t, d}); };
    }
};

static void testPlayer(const std::string& dir) {
    SceneImage img; img.load(readFile(dir + "/scenes/scenes.image"));
    Scene sc; img.loadScene("rftest/intro.vcd", sc);
    float clock = 0;
    FakeHost fh(&clock);
    ScenePlayer p(sc, &fh.h);
    std::vector<std::pair<int, float>> trig;
    bool finished = false;
    p.onTrigger = [&](int n) { trig.push_back({n, clock}); };
    p.onFinished = [&] { finished = true; };
    p.resolveActor = [](const std::string& a, int& e, Vec3& pos) { if (a == "narrator") { e = 7; pos = {1, 2, 3}; return true; } return false; };
    p.start();
    CHECK(p.state() == ScenePlayer::State::Playing);
    const float dt = 0.05f;
    while (p.active() && clock < 20) { clock += dt; p.update(dt); }
    CHECK(finished && p.state() == ScenePlayer::State::Finished);
    CHECK(fh.sounds.size() == 2);
    CHECK(fh.sounds[0].name == "RFTest.Line1" && fh.sounds[0].positional && fh.sounds[0].entity == 7);
    CHECK(near(fh.sounds[0].t, 0.2f, 0.06f) && near(fh.sounds[1].t, 2.6f, 0.06f));
    CHECK(trig.size() == 2 && trig[0].first == 1 && trig[1].first == 3);
    CHECK(near(trig[0].second, 1.0f, 0.06f) && near(trig[1].second, 3.0f, 0.06f));
    CHECK(fh.caps.size() == 2 && fh.caps[0].first == "RFTest.Line1" && near(fh.caps[0].second, 2.0f));
    CHECK(near(p.duration(), 4.1f));

    // loop: speak at 0.0, loop at 1.0 back to 0.0, 2 repeats -> 3 plays
    Scene lp; img.loadScene("rftest/looper.vcd", lp);
    clock = 0; FakeHost f2(&clock);
    ScenePlayer pl(lp, &f2.h);
    pl.start();
    while (pl.active() && clock < 20) { clock += dt; pl.update(dt); }
    CHECK(f2.sounds.size() == 3);
    CHECK(pl.state() == ScenePlayer::State::Finished);

    // pause freezes time; cancel stops sounds and does not report finished
    Scene sh; img.loadScene("rftest/short.vcd", sh);
    clock = 0; FakeHost f3(&clock);
    ScenePlayer ps(sh, &f3.h);
    bool fin3 = false; ps.onFinished = [&] { fin3 = true; };
    ps.start();
    clock += 0.1f; ps.update(0.1f);
    CHECK(f3.sounds.size() == 1);
    ps.pause();
    float t0 = ps.time();
    for (int i = 0; i < 40; i++) { clock += dt; ps.update(dt); }
    CHECK(near(ps.time(), t0) && !fin3);
    ps.resume();
    ps.cancel();
    CHECK(ps.state() == ScenePlayer::State::Canceled && !fin3 && f3.stopped >= 1);

    // soundDuration overrides speak length (host reports 3 s for a 1.5 s event)
    clock = 0; FakeHost f4(&clock);
    f4.h.soundDuration = [](const std::string&) { return 3.0f; };
    ScenePlayer pd(sh, &f4.h);
    pd.start();
    CHECK(near(pd.duration(), 3.0f));
}

static void testEntities(const std::string& dir) {
    SceneImage img; img.load(readFile(dir + "/scenes/scenes.image"));
    BspEntity se;
    auto add = [&](BspEntity& e, const char* k, const char* v) { std::string lk = k; for (auto& c : lk) c = (char)std::tolower((unsigned char)c); e.kv[lk] = v; e.all.push_back({lk, v}); };
    add(se, "classname", "logic_choreographed_scene"); add(se, "targetname", "scn");
    add(se, "SceneFile", "scenes/rftest/intro.vcd"); add(se, "target1", "narrator");
    add(se, "OnStart", "rec,Input_a,,0,-1"); add(se, "OnTrigger1", "rec,Input_t1,,0,-1");
    add(se, "OnTrigger3", "rec,Input_t3,,0,-1"); add(se, "OnCompletion", "rec,Input_done,,0,-1");
    add(se, "OnCanceled", "rec,Input_cancel,,0,-1");
    BspEntity actor; add(actor, "classname", "info_target"); add(actor, "targetname", "narrator"); add(actor, "origin", "10 20 30");
    BspEntity rec; add(rec, "classname", "info_target"); add(rec, "targetname", "rec");
    BspEntity lst; add(lst, "classname", "logic_scene_list_manager"); add(lst, "targetname", "mgr"); add(lst, "scene0", "scn");
    EntitySystem es;
    if (getenv("RF_DBG")) es.log = [](const std::string& m) { std::printf("%s\n", m.c_str()); };
    es.load({se, actor, rec, lst});
    float clock = 0; FakeHost fh(&clock);
    SceneManager mgr;
    mgr.host = fh.h;
    mgr.loader = [&](const std::string& f) -> std::shared_ptr<const Scene> {
        auto s = std::make_shared<Scene>();
        return img.loadScene(f, *s) ? s : nullptr;
    };
    mgr.attach(es);
    es.sendInput("scn", "Start", "", 0, nullptr, nullptr);
    for (int i = 0; i < 100; i++) { clock += 0.05f; es.update(0.05f); mgr.update(0.05f); }
    CHECK(es.firedCount("scn", "OnStart") == 1);
    CHECK(es.firedCount("scn", "OnTrigger1") == 1 && es.firedCount("scn", "OnTrigger3") == 1);
    CHECK(es.firedCount("scn", "OnCompletion") == 1);
    CHECK(es.inputCount("rec", "input_t1") == 1 && es.inputCount("rec", "input_done") == 1);
    CHECK(fh.sounds.size() == 2 && fh.sounds[0].entity > 0);   // actor "narrator" resolved by targetname
    // cancel mid-scene
    fh.sounds.clear();
    es.sendInput("scn", "Start", "", 0, nullptr, nullptr);
    for (int i = 0; i < 10; i++) { clock += 0.05f; es.update(0.05f); mgr.update(0.05f); }
    es.sendInput("scn", "Cancel", "", 0, nullptr, nullptr);
    for (int i = 0; i < 100; i++) { clock += 0.05f; es.update(0.05f); mgr.update(0.05f); }
    CHECK(es.firedCount("scn", "OnCanceled") == 1);
    CHECK(es.firedCount("scn", "OnCompletion") == 1);   // unchanged
    // scene list manager: Shutdown cancels the scenes it lists
    es.sendInput("scn", "Start", "", 0, nullptr, nullptr);
    for (int i = 0; i < 10; i++) { clock += 0.05f; es.update(0.05f); mgr.update(0.05f); }
    CHECK(mgr.activeCount() == 1);
    es.sendInput("mgr", "Shutdown", "", 0, nullptr, nullptr);
    for (int i = 0; i < 5; i++) { clock += 0.05f; es.update(0.05f); mgr.update(0.05f); }
    CHECK(mgr.activeCount() == 0 && es.firedCount("scn", "OnCanceled") == 2);
    // playFile (script command path)
    int id = mgr.playFile("scenes/rftest/short.vcd");
    CHECK(id > 0 && mgr.player(id));
    CHECK(mgr.playFile("scenes/rftest/none.vcd") == 0);
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: test_scenes DIR [DIR_V3]\n"); return 2; }
    std::string dir = argv[1];
    testImage(dir, 2);
    if (argc > 2) testImage(argv[2], 3);
    testTextVcd(dir);
    testCaptions(dir);
    testMarkup();
    testPlayer(dir);
    testEntities(dir);
    std::printf(fails ? "%d FAILURES\n" : "scenes: all ok\n", fails);
    return fails ? 1 : 0;
}
