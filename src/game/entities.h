#pragma once
// Entity system + Source-style I/O (outputs -> inputs with delays). Clean-room design.
#include "core/math.h"
#include "formats/bsp.h"
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace rf {

class EntitySystem;

struct Output {           // parsed "OnTrigger" "target,Input,param,delay,times"
    std::string name;     // lowercase output name, e.g. "ontrigger"
    std::string target;   // targetname or special (!activator, !caller, !self, !player), may contain '*' wildcard at end
    std::string input;    // lowercase
    std::string param;
    float delay = 0;
    int times = -1;       // -1 = infinite
};

struct Entity {
    int id = 0;
    std::string classname, targetname;   // lowercase classname; targetname as-is (matching is case-insensitive)
    std::unordered_map<std::string, std::string> kv;   // lowercase keys (from BSP)
    std::vector<Output> outputs;
    Vec3 origin, angles;
    bool removed = false;
    bool enabled = true;
    void* userdata = nullptr;            // game-side component pointer
    std::unordered_map<std::string, float> state;   // per-entity runtime values used by built-in logic_* behaviour
    std::string get(const std::string& k, const std::string& def = "") const;
    float getFloat(const std::string& k, float def = 0) const;
    int getInt(const std::string& k, int def = 0) const;
    int spawnflags() const { return getInt("spawnflags"); }
};

// Handler for an input on a class. Return true if handled.
using InputHandler = std::function<bool(EntitySystem&, Entity& self, const std::string& param, Entity* activator, Entity* caller)>;
using ThinkFn = std::function<void(EntitySystem&, Entity&, float dt)>;

class EntitySystem {
public:
    // Build from BSP entities. Output keys are recognized by: key starts with "on" OR key is a known output,
    // and value contains 4 separators. Separator is ',' (older) or ESC 0x1B (Portal 2 / newer).
    void load(const std::vector<BspEntity>& ents);
    void clear();
    // Create a runtime entity (e.g. the player). Pointers to existing entities stay valid (capacity is reserved
    // at load); returns nullptr if the reserve is exhausted.
    Entity* spawn(const std::string& classname, const std::string& targetname = "");

    Entity* byId(int id);
    std::vector<Entity*> findByName(const std::string& name, Entity* activator = nullptr, Entity* caller = nullptr, Entity* self = nullptr);
    std::vector<Entity*> findByClass(const std::string& cls);
    std::vector<Entity>& all() { return ents_; }

    // Register behaviour. Class "*" handlers apply to every entity (generic inputs).
    void onInput(const std::string& cls, const std::string& input, InputHandler h);
    void onThink(const std::string& cls, ThinkFn f);

    // Fire output `name` of `self` (enqueues every matching Output honoring delay/times).
    void fireOutput(Entity& self, const std::string& name, Entity* activator, const std::string& overrideParam = "");
    // Immediately/delayed send an input to targets.
    void sendInput(const std::string& target, const std::string& input, const std::string& param, float delay, Entity* activator, Entity* caller);

    // Advance time: deliver due events (in order of due time, then FIFO), run thinks.
    void update(float dt);
    float time() const { return time_; }
    int pendingEvents() const { return (int)queue_.size(); }
    // Remove queued events sent by `callerId` (logic_relay CancelPending).
    void cancelPending(int callerId);
    // How many times output `output` of entities named `targetname` fired (case-insensitive; for tests/debug).
    int firedCount(const std::string& targetname, const std::string& output) const;
    // How many inputs `input` were delivered to entities named `targetname`.
    int inputCount(const std::string& targetname, const std::string& input) const;
    static std::string lower(std::string s);

    // Generic inputs handled by the system itself for all entities:
    //  AddOutput ("outputname target:input:param:delay:times" or "key value"), Kill, KillHierarchy,
    //  Enable/Disable (sets enabled), FireUser1-4 -> OnUser1-4, and for logic_relay: Trigger -> OnTrigger,
    //  logic_auto: OnMapSpawn fired on first update(), logic_timer basics (RefireTime, Enable/Disable, OnTimer),
    //  math_counter (Add/Subtract/SetValue, OnHitMax/OnHitMin/OutValue), logic_compare, logic_branch (SetValue, Test,
    //  Toggle, OnTrue/OnFalse), logic_case (InValue -> OnCaseNN / OnDefault), logic_coop_manager left to game.
    std::function<void(const std::string&)> log;   // optional debug log

private:
    struct Event { float due; uint64_t seq; std::string target, input, param; int activator, caller; };
    void deliver(const Event& e);
    std::vector<Entity> ents_;
    std::unordered_map<std::string, std::unordered_map<std::string, InputHandler>> inputs_;
    std::unordered_map<std::string, std::vector<ThinkFn>> thinks_;
    std::vector<Event> queue_;
    std::unordered_map<std::string, int> fired_, inputsSeen_;
    bool builtinInput(Entity& e, const std::string& input, const std::string& param, Entity* activator, Entity* caller);
    void builtinThink(Entity& e, float dt);
    float time_ = 0;
    uint64_t seq_ = 0;
    bool spawned_ = false;
};

} // namespace rf
