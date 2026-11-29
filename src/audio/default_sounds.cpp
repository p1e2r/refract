// Default gameplay sound names (see default_sounds.h). These are best-known soundscript entry names; they are
// only names to look up in the user's own files (nothing is bundled). Unverified guesses are marked "?" - check
// them against the real scripts/game_sounds*.txt and fix the order here (or in default_sounds.txt).
#include "audio/default_sounds.h"
#include "core/log.h"
#include <array>
#include <fstream>
#include <sstream>

namespace rf {

namespace {

struct Entry { const char* key; std::vector<std::string> names; };

std::array<Entry, (size_t)DefaultSound::Count>& table() {
    static std::array<Entry, (size_t)DefaultSound::Count> t = {{
        {"floor_button_down",       {"Portal.button_down", "Portal.ButtonDown"}},
        {"floor_button_up",         {"Portal.button_up", "Portal.ButtonUp"}},
        {"pedestal_button_press",   {"Portal.button_press" /*?*/, "Portal.button_down"}},
        {"pedestal_button_release", {"Portal.button_release" /*?*/, "Portal.button_up"}},
        {"door_open",               {"prop_testchamber_door.open" /*?*/, "TestChamberDoor.Open" /*?*/, "Portal.door_open" /*?*/}},
        {"door_close",              {"prop_testchamber_door.close" /*?*/, "TestChamberDoor.Close" /*?*/, "Portal.door_close" /*?*/}},
        {"cube_pickup",             {"PortalPlayer.ObjectUse" /*?*/, "Player.PickupWeapon"}},
        {"cube_drop",               {"PortalPlayer.ObjectUseStop" /*?*/, "PortalPlayer.ObjectUseNoGun" /*?*/}},
        {"cube_fizzle",             {"Prop.Fizzled" /*?*/, "Portal.fizzle_moved"}},
        {"portal_open_blue",        {"Portal.open_blue"}},
        {"portal_open_orange",      {"Portal.open_red"}},
        {"portal_fizzle",           {"Portal.fizzle_moved", "Portal.close_blue"}},
        {"portal_ambient_loop",     {"Portal.ambient_loop" /*?*/}},
        {"portal_enter",            {"PortalPlayer.EnterPortal", "PortalPlayer.ExitPortal"}},
        {"portalgun_fire_blue",     {"Weapon_Portalgun.fire_blue"}},
        {"portalgun_fire_orange",   {"Weapon_Portalgun.fire_red"}},
        {"portal_invalid_surface",  {"Portal.fizzle_invalid_surface"}},
        {"player_land",             {"PortalPlayer.FallRecover" /*?*/, "Player.JumpLand" /*?*/}},
        // used only when the floor's material/surfaceproperties give no step sound
        {"footstep_left",           {"Default.StepLeft", "Concrete.StepLeft"}},
        {"footstep_right",          {"Default.StepRight", "Concrete.StepRight"}},
        {"use_denied",              {"Player.UseDeny", "HL2Player.UseDeny"}},
    }};
    return t;
}

struct Resolved { bool done = false; std::string name; };
std::array<Resolved, (size_t)DefaultSound::Count>& resolved() { static std::array<Resolved, (size_t)DefaultSound::Count> r; return r; }
Audio*& resolvedFor() { static Audio* a = nullptr; return a; }

} // namespace

const char* defaultSoundKey(DefaultSound s) { return table()[(size_t)s].key; }
const std::vector<std::string>& defaultSoundCandidates(DefaultSound s) { return table()[(size_t)s].names; }

void resetDefaultSounds() { for (auto& r : resolved()) r = Resolved{}; resolvedFor() = nullptr; }

std::string resolveDefaultSound(Audio& audio, DefaultSound s) {
    if (resolvedFor() != &audio) { resetDefaultSounds(); resolvedFor() = &audio; }
    Resolved& r = resolved()[(size_t)s];
    if (!r.done) {
        r.done = true;
        for (const std::string& n : defaultSoundCandidates(s)) if (audio.hasSound(n)) { r.name = n; break; }
        static bool missLogged[(size_t)DefaultSound::Count] = {};
        if (r.name.empty() && !missLogged[(size_t)s]) {
            missLogged[(size_t)s] = true;   // once per run, not once per map
            std::string all;
            for (const std::string& n : defaultSoundCandidates(s)) all += (all.empty() ? "" : ", ") + n;
            RF_LOG("audio: no sound for event '%s' (tried: %s) - add the right name to default_sounds.txt", defaultSoundKey(s), all.c_str());
        }
    }
    return r.name;
}

SoundHandle playDefaultSound(Audio& audio, DefaultSound s, const Vec3* pos, int entity, float volume, bool loop) {
    std::string n = resolveDefaultSound(audio, s);
    if (n.empty()) return 0;
    SoundParams p;
    if (pos) { p.positional = true; p.pos = *pos; }
    p.entity = entity;
    p.volume = volume;
    p.loop = loop;
    return audio.play(n, p);
}

int loadDefaultSoundOverrides(const std::string& path) {
    std::ifstream f(path);
    if (!f) return 0;
    int n = 0;
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream ss(line);
        std::string key, names;
        if (!(ss >> key) || key[0] == '#' || key.rfind("//", 0) == 0) continue;
        std::getline(ss, names);
        std::vector<std::string> list;
        std::string cur;
        for (char c : names + ",") {
            if (c == ',') { size_t a = cur.find_first_not_of(" \t\r\""), b = cur.find_last_not_of(" \t\r\""); if (a != std::string::npos) list.push_back(cur.substr(a, b - a + 1)); cur.clear(); }
            else cur += c;
        }
        bool found = false;
        for (auto& e : table()) if (key == e.key) { if (!list.empty()) { e.names = list; n++; } found = true; }
        if (!found) RF_LOG("audio: %s: unknown event '%s'", path.c_str(), key.c_str());
    }
    resetDefaultSounds();
    if (n) RF_LOG("audio: %d default sound overrides from %s", n, path.c_str());
    return n;
}

} // namespace rf
