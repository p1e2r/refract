// Tests for the VScript host: Squirrel VM + Portal 2-era API on a bare EntitySystem (no Game/renderer).
// Uses only original test scripts from tests/vscripts/.
#include "script/vscript.h"
#include "core/vfs.h"
#include "game/entities.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace rf;

static int g_fail = 0, g_checks = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; auto _a = (a); auto _b = (b); if (!(_a == _b)) { std::printf("FAIL %s:%d: %s == %s  (got '%s')\n", __FILE__, __LINE__, #a, #b, toS(_a).c_str()); g_fail++; } } while (0)
static std::string toS(const std::string& s) { return s; }
static std::string toS(const char* s) { return s; }
static std::string toS(int v) { return std::to_string(v); }
static std::string toS(float v) { return std::to_string(v); }
static std::string toS(bool v) { return v ? "true" : "false"; }

// Maps scripts/vscripts/<x> to tests/vscripts/<x>.
struct ScriptDirMount : Mount {
    std::string dir;
    explicit ScriptDirMount(std::string d) : dir(std::move(d)) {}
    std::optional<Bytes> read(const std::string& p) override {
        const std::string pre = "scripts/vscripts/";
        if (p.rfind(pre, 0) != 0) return std::nullopt;
        std::ifstream f(dir + "/" + p.substr(pre.size()), std::ios::binary);
        if (!f) return std::nullopt;
        std::stringstream ss; ss << f.rdbuf(); std::string s = ss.str();
        return Bytes(s.begin(), s.end());
    }
    bool exists(const std::string& p) override { return read(p).has_value(); }
    void list(const std::string&, const std::string&, std::vector<std::string>&) override {}
};

static BspEntity ent(std::vector<std::pair<std::string, std::string>> kvs) {
    BspEntity e;
    for (auto& [k, v] : kvs) { e.kv[EntitySystem::lower(k)] = v; e.all.push_back({EntitySystem::lower(k), v}); }
    return e;
}
static float num(const std::string& s) { return (float)std::atof(s.c_str()); }
static bool contains(const std::vector<std::string>& v, const std::string& s) {
    for (auto& x : v) if (x.find(s) != std::string::npos) return true;
    return false;
}
static void step(EntitySystem& ents, ScriptSystem& s, float seconds, float dt = 0.05f) {
    for (float t = 0; t < seconds - 1e-4f; t += dt) { ents.update(dt); s.tick(dt); }
}

int main() {
    EntitySystem ents;
    ents.load({
        ent({{"classname", "worldspawn"}}),
        ent({{"classname", "logic_script"}, {"targetname", "rf_scripted"}, {"vscripts", "rf_entity.nut"},
             {"thinkfunction", "Think"}, {"Group00", "rf_relay"}, {"Group01", "rf_door"}}),
        ent({{"classname", "logic_relay"}, {"targetname", "rf_relay"}, {"OnTrigger", "rf_counter,Add,1,0,-1"}}),
        ent({{"classname", "math_counter"}, {"targetname", "rf_counter"}, {"max", "100"}}),
        ent({{"classname", "func_door"}, {"targetname", "rf_door"}, {"origin", "10 20 30"}}),
        ent({{"classname", "prop_weighted_cube"}, {"targetname", "cube_a"}, {"origin", "100 0 0"}}),
        ent({{"classname", "prop_weighted_cube"}, {"targetname", "cube_b"}, {"origin", "300 0 0"}, {"model", "models/test/cube.mdl"}}),
        ent({{"classname", "info_target"}, {"targetname", "child"}, {"parentname", "rf_door"}}),
        ent({{"classname", "info_target"}, {"targetname", "child2"}, {"parentname", "rf_door,attach"}}),
    });
    Entity* pl = ents.spawn("player", "!player");
    CHECK(pl != nullptr);

    Vfs vfs;
    vfs.add(std::make_unique<ScriptDirMount>(RF_TEST_VSCRIPTS), "tests");

    ScriptSystem s;
    std::vector<std::string> printed, console;
    std::string centre; int propsCreated = 0;
    s.onPrint = [&](const std::string& l) { printed.push_back(l); };
    ScriptHost h;
    h.mapName = "rf_unit";
    h.centerPrint = [&](const std::string& t) { centre = t; };
    h.console = [&](const std::string& c) { console.push_back(c); };
    h.propCreated = [&](Entity&) { propsCreated++; };
    std::vector<std::string> sounds; int destroyed = 0;
    h.emitSound = [&](Entity* e, const std::string& snd, Vec3 p) { sounds.push_back((e ? e->targetname : std::string("?")) + ":" + snd + "@" + std::to_string((int)p.x)); };
    h.stopSound = [&](Entity& e, const std::string& snd) { sounds.push_back("stop " + e.targetname + ":" + snd); };
    h.destroyed = [&](Entity&) { destroyed++; };
    s.init(ents, vfs, h);
    CHECK(s.active());
    s.mapSpawn();
    CHECK_EQ(s.errorCount(), 0);

    // ---- globals, mapspawn
    CHECK_EQ(s.eval("::mapspawn_ran"), "true");
    CHECK_EQ(s.eval("::spawn_count"), "1");
    CHECK_EQ(s.eval("GetMapName()"), "rf_unit");
    CHECK_EQ(s.eval("::map_script_ran"), "after mapspawn");
    CHECK_EQ(s.eval("IsMultiplayer()"), "false");
    CHECK_EQ(s.eval("GetBluePlayerIndex()"), "1");
    CHECK_EQ(s.eval("GetOrangePlayerIndex()"), "2");
    CHECK_EQ(s.eval("RandomInt(3, 3)"), "3");
    { float r = num(s.eval("RandomFloat(2, 4)")); CHECK(r >= 2 && r <= 4); }
    CHECK(s.eval("UniqueString()") != s.eval("UniqueString()"));
    CHECK(s.run("printl(\"hello \" + 5); print(\"part\"); print(\"ial\\n\"); Msg(\"msg line\\n\");"));
    CHECK(contains(printed, "hello 5"));
    CHECK(contains(printed, "partial"));
    CHECK(contains(printed, "msg line"));

    // ---- Vector
    CHECK_EQ(s.eval("Vector(1, 2, 3).Dot(Vector(4, 5, 6))"), "32");
    CHECK_EQ(s.eval("Vector(3, 4, 0).Length()"), "5");
    CHECK_EQ(s.eval("Vector(3, 4, 0).LengthSqr()"), "25");
    CHECK_EQ(s.eval("Vector(1, 0, 0).Cross(Vector(0, 1, 0)).z"), "1");
    CHECK_EQ(s.eval("(Vector(1, 1, 1) + Vector(1, 2, 3) * 2).y"), "5");
    CHECK_EQ(s.eval("(Vector(5, 5, 5) - Vector(1, 2, 3)).z"), "2");
    CHECK_EQ(s.eval("Vector(1, 2, 3).ToKVString()"), "1 2 3");
    CHECK_EQ(s.eval("typeof Vector()"), "Vector");
    CHECK(s.run("::nv <- Vector(0, 3, 4); ::nl <- ::nv.Norm();"));
    CHECK_EQ(s.eval("::nl"), "5");
    CHECK(std::fabs(num(s.eval("::nv.z")) - 0.8f) < 1e-5f);

    // ---- Entities
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_door\").GetClassname()"), "func_door");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"RF_DOOR\") != null"), "true");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"nothing_here\")"), "null");
    CHECK(s.run("::n <- 0; local e = null; while ((e = Entities.FindByName(e, \"cube_*\")) != null) ::n++;"));
    CHECK_EQ(s.eval("::n"), "2");
    CHECK(s.run("::all <- 0; for (local e = Entities.First(); e != null; e = Entities.Next(e)) ::all++;"));
    CHECK_EQ(num(s.eval("::all")), (float)ents.all().size());
    CHECK_EQ(s.eval("Entities.FindByClassname(null, \"player\").IsPlayer()"), "true");
    CHECK_EQ(s.eval("GetPlayer() == Entities.FindByClassname(null, \"player\")"), "true");
    CHECK_EQ(s.eval("PlayerInstanceFromIndex(1) == GetPlayer()"), "true");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"!player\") == GetPlayer()"), "true");
    CHECK_EQ(s.eval("Entities.FindByClassnameNearest(\"prop_weighted_cube\", Vector(290, 0, 0), 0).GetName()"), "cube_b");
    CHECK_EQ(s.eval("Entities.FindByNameNearest(\"cube_*\", Vector(0, 0, 0), 500).GetName()"), "cube_a");
    CHECK_EQ(s.eval("Entities.FindInSphere(null, Vector(100, 0, 0), 10).GetName()"), "cube_a");
    CHECK_EQ(s.eval("Entities.FindByClassnameWithin(null, \"prop_weighted_cube\", Vector(0, 0, 0), 150).GetName()"), "cube_a");
    CHECK_EQ(s.eval("Entities.FindByClassnameWithin(null, \"prop_weighted_cube\", Vector(0, 0, 0), 50)"), "null");
    CHECK_EQ(s.eval("Entities.FindByModel(null, \"models/test/cube.mdl\").GetName()"), "cube_b");
    CHECK_EQ(s.eval("Entities.FindByClassname(null, \"prop_weighted_*\").GetName()"), "cube_a");

    // ---- entity handle methods
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_door\").GetOrigin().z"), "30");
    CHECK(s.run("Entities.FindByName(null, \"cube_a\").SetOrigin(Vector(1, 2, 3))"));
    CHECK_EQ(ents.findByName("cube_a")[0]->origin.y, 2.f);
    CHECK(s.run("Entities.FindByName(null, \"cube_a\").SetAngles(0, 90, 0)"));
    CHECK(std::fabs(num(s.eval("Entities.FindByName(null, \"cube_a\").GetForwardVector().y")) - 1.f) < 1e-4f);
    CHECK_EQ(s.eval("Entities.FindByName(null, \"cube_a\").GetAngles().y"), "90");
    CHECK(s.run("Entities.FindByName(null, \"cube_a\").SetVelocity(Vector(0, 0, 7))"));
    CHECK_EQ(s.eval("Entities.FindByName(null, \"cube_a\").GetVelocity().z"), "7");
    CHECK_EQ(s.eval("GetPlayer().GetHealth()"), "100");
    CHECK(s.run("Entities.FindByName(null, \"cube_a\").SetHealth(50)"));
    CHECK_EQ(s.eval("Entities.FindByName(null, \"cube_a\").GetHealth()"), "50");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_door\").FirstMoveChild().GetName()"), "child");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"child\").NextMovePeer().GetName()"), "child2");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"child2\").GetMoveParent().GetName()"), "rf_door");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"child\").GetRootMoveParent().GetName()"), "rf_door");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"cube_b\").GetModelName()"), "models/test/cube.mdl");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_door\").entindex()"), "4");
    CHECK(s.eval("\"\" + Entities.FindByName(null, \"rf_door\")").find("func_door") != std::string::npos);
    CHECK(!s.eval("Entities.FindByName(null, \"rf_door\").GetScriptId()").empty());
    CHECK(s.run("Entities.FindByName(null, \"child\").__KeyValueFromString(\"targetname\", \"renamed\")"));
    CHECK_EQ((int)ents.findByName("renamed").size(), 1);
    CHECK(s.run("Entities.FindByName(null, \"renamed\").__KeyValueFromVector(\"origin\", Vector(4, 5, 6))"));
    CHECK_EQ(ents.findByName("renamed")[0]->origin.z, 6.f);
    CHECK(s.run("Entities.FindByName(null, \"renamed\").__KeyValueFromInt(\"spawnflags\", 3)"));
    CHECK_EQ(ents.findByName("renamed")[0]->spawnflags(), 3);
    CHECK(s.run("Entities.FindByName(null, \"renamed\").SetSize(Vector(-1, -2, -3), Vector(1, 2, 3))"));
    CHECK_EQ(s.eval("Entities.FindByName(null, \"renamed\").GetBoundingMaxs().y"), "2");

    // ---- entity scopes, logic_script groups
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().spawned"), "true");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().self.GetName()"), "rf_scripted");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().EntityGroup[0].GetName()"), "rf_relay");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().EntityGroup[1].GetName()"), "rf_door");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().EntityGroup[2]"), "null");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"cube_b\").GetScriptScope()"), "null");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"cube_b\").ValidateScriptScope()"), "true");

    // ---- think functions: default 0.1 s, returned interval, AddThinkToEnt
    float t0 = num(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().thinks"));
    step(ents, s, 1.0f);
    float t1 = num(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().thinks"));
    CHECK(t1 - t0 >= 9 && t1 - t0 <= 11);
    CHECK(s.run("local c = Entities.FindByName(null, \"cube_a\"); c.ValidateScriptScope();"
                "IncludeScript(\"rf_include\", c.GetScriptScope()); AddThinkToEnt(c, \"SlowThink\");"));
    CHECK_EQ(s.eval("Entities.FindByName(null, \"cube_a\").GetScriptScope().included_value"), "42");
    step(ents, s, 2.0f);
    { float slow = num(s.eval("Entities.FindByName(null, \"cube_a\").GetScriptScope().slow")); CHECK(slow >= 4 && slow <= 5); }
    CHECK(s.run("AddThinkToEnt(Entities.FindByName(null, \"cube_a\"), null)"));
    { float a = num(s.eval("Entities.FindByName(null, \"cube_a\").GetScriptScope().slow")); step(ents, s, 1.0f);
      CHECK_EQ(num(s.eval("Entities.FindByName(null, \"cube_a\").GetScriptScope().slow")), a); }
    CHECK_EQ(s.eval("Time() > 3.9"), "true");

    // ---- EntFire / DoEntFire / EntFireByHandle
    CHECK(s.run("EntFire(\"rf_relay\", \"Trigger\")"));
    ents.update(0.01f);
    CHECK_EQ(ents.firedCount("rf_relay", "OnTrigger"), 1);
    CHECK_EQ(ents.findByName("rf_counter")[0]->state["value"], 1.f);
    CHECK(s.run("EntFire(\"rf_relay\", \"Trigger\", \"\", 0.5)"));
    step(ents, s, 0.3f);
    CHECK_EQ(ents.firedCount("rf_relay", "OnTrigger"), 1);
    step(ents, s, 0.4f);
    CHECK_EQ(ents.firedCount("rf_relay", "OnTrigger"), 2);
    CHECK(s.run("DoEntFire(\"rf_counter\", \"Add\", \"5\", 0, null, null)"));
    ents.update(0.01f);
    CHECK_EQ(ents.findByName("rf_counter")[0]->state["value"], 7.f);
    CHECK(s.run("EntFireByHandle(Entities.FindByName(null, \"cube_b\"), \"FireUser2\", \"\", 0, null, null)"));
    ents.update(0.01f);
    CHECK_EQ(ents.inputCount("cube_b", "fireuser2"), 1);
    // EntFire from an entity scope: "!self" resolves to that entity
    CHECK(s.run("EntFire(\"!self\", \"FireUser3\")", "selftest", ents.findByName("rf_relay")[0]));
    ents.update(0.01f);
    CHECK_EQ(ents.inputCount("rf_relay", "fireuser3"), 1);

    // ---- ConnectOutput / DisconnectOutput
    ents.sendInput("rf_scripted", "FireUser1", "", 0, pl, nullptr);
    ents.update(0.01f);
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().presses"), "1");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().lastActivator == GetPlayer()"), "true");
    CHECK(s.run("Entities.FindByName(null, \"rf_scripted\").DisconnectOutput(\"OnUser1\", \"OnUser1Fired\")"));
    ents.sendInput("rf_scripted", "FireUser1", "", 0, pl, nullptr);
    ents.update(0.01f);
    CHECK_EQ(s.eval("Entities.FindByName(null, \"rf_scripted\").GetScriptScope().presses"), "1");

    // ---- inputs: RunScriptCode (backticks), RunScriptFile, CallScriptFunction
    ents.sendInput("rf_scripted", "RunScriptCode", "::rsc <- `hi ` + self.GetName() + (activator == GetPlayer())", 0, pl, nullptr);
    ents.sendInput("cube_b", "RunScriptCode", "::cb <- self.GetName()", 0, nullptr, nullptr);
    ents.sendInput("rf_scripted", "CallScriptFunction", "Hello", 0, nullptr, nullptr);
    ents.sendInput("cube_b", "RunScriptFile", "rf_include", 0, nullptr, nullptr);
    ents.update(0.01f);
    CHECK_EQ(s.eval("::rsc"), "hi rf_scriptedtrue");
    CHECK_EQ(s.eval("::cb"), "cube_b");
    CHECK_EQ(s.eval("::hello_from"), "rf_scripted");
    CHECK_EQ(s.eval("Entities.FindByName(null, \"cube_b\").GetScriptScope().included_value"), "42");
    CHECK(s.callFunction(*ents.findByName("rf_scripted")[0], "Hello"));

    // ---- HUD, console, props
    CHECK(s.run("ScriptPrintMessageCenterAll(\"centre text\")"));
    CHECK_EQ(centre, "centre text");
    CHECK(s.run("SendToConsole(\"setpos 1 2 3; sv_cheats 1; echo from console; changelevel rf_next\")"));
    CHECK_EQ((int)console.size(), 2);
    if (console.size() == 2) { CHECK_EQ(console[0], "setpos 1 2 3"); CHECK_EQ(console[1], "map rf_next"); }
    CHECK(contains(printed, "from console"));
    CHECK(s.run("::prop <- CreateProp(\"prop_dynamic\", Vector(5, 6, 7), \"models/test/prop.mdl\", 0)"));
    CHECK_EQ(s.eval("::prop.GetModelName()"), "models/test/prop.mdl");
    CHECK_EQ(s.eval("::prop.GetOrigin().y"), "6");
    CHECK_EQ(propsCreated, 1);
    CHECK(s.run("::prop.SetModel(\"models/test/other.mdl\")"));
    CHECK_EQ(s.eval("::prop.GetModelName()"), "models/test/other.mdl");

    // ---- sounds
    CHECK(s.run("Entities.FindByName(null, \"cube_a\").EmitSound(\"Rf.TestSound\")"));
    CHECK(s.run("Entities.FindByName(null, \"cube_a\").StopSound(\"Rf.TestSound\")"));
    CHECK_EQ((int)sounds.size(), 2);
    if (sounds.size() == 2) { CHECK_EQ(sounds[0], "cube_a:Rf.TestSound@1"); CHECK_EQ(sounds[1], "stop cube_a:Rf.TestSound"); }

    // ---- Destroy / IsValid
    CHECK(s.run("::h <- Entities.FindByName(null, \"cube_b\"); ::h.Destroy();"));
    CHECK_EQ(s.eval("::h.IsValid()"), "false");
    CHECK_EQ(destroyed, 1);
    CHECK_EQ(s.eval("Entities.FindByName(null, \"cube_b\")"), "null");

    // ---- errors: logged with file:line, never fatal
    int e0 = s.errorCount();
    CHECK(!s.run("this_is_not_defined();"));
    CHECK_EQ(s.errorCount(), e0 + 1);
    CHECK(s.lastError().find("console:1") != std::string::npos);
    CHECK(!s.run("function (", "syntaxtest"));
    CHECK(s.lastError().find("syntaxtest:1") != std::string::npos);
    CHECK(!s.runFile("rf_errors"));
    CHECK(s.lastError().find("rf_errors.nut:4") != std::string::npos);
    CHECK(s.lastError().find("missing_variable") != std::string::npos);
    CHECK(!s.runFile("rf_syntax.nut"));
    CHECK(s.lastError().find("rf_syntax.nut:2") != std::string::npos);
    CHECK(!s.runFile("does_not_exist"));
    CHECK(!s.runFile("does_not_exist"));
    CHECK(!s.run("::h.GetName()"));                    // removed entity handle -> script error
    CHECK(!s.run("Assert(false, \"boom\")"));
    CHECK(s.lastError().find("boom") != std::string::npos);
    CHECK(s.run("EntFire(\"rf_scripted\", \"CallScriptFunction\", \"NoSuchFunction\")"));
    ents.update(0.01f);
    CHECK(s.lastError().find("NoSuchFunction") != std::string::npos);
    int e1 = s.errorCount();
    CHECK(s.run("AddThinkToEnt(Entities.FindByName(null, \"rf_scripted\"), \"BadThink\")"));
    step(ents, s, 0.5f);
    CHECK(s.errorCount() > e1);
    CHECK(s.lastError().find("rf_entity.nut:26") != std::string::npos);
    CHECK_EQ(s.eval("1 + 1"), "2");                     // VM still fine

    // ---- re-init: fresh VM; old handlers are harmless after shutdown / destruction
    s.init(ents, vfs, h);
    CHECK_EQ(s.eval("\"mapspawn_ran\" in getroottable()"), "false");
    s.mapSpawn();
    CHECK_EQ(s.eval("::spawn_count"), "1");
    s.shutdown();
    CHECK(!s.active());
    CHECK_EQ(s.eval("1"), "<error>");
    ents.sendInput("rf_relay", "RunScriptCode", "printl(1)", 0, nullptr, nullptr);
    ents.update(0.01f);
    {
        ScriptSystem tmp;
        tmp.init(ents, vfs, h);
        CHECK(tmp.run("::x <- 1"));
    }
    ents.sendInput("rf_relay", "RunScriptCode", "printl(1)", 0, nullptr, nullptr);
    ents.update(0.01f);   // must not touch the destroyed ScriptSystem

    std::printf("%s: %d checks, %d failures\n", g_fail ? "FAILED" : "OK", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
