#pragma once
// Aerial faith plates: trigger_catapult (clean-room).
#include "core/math.h"
#include <string>
#include <vector>

namespace rf {

struct Catapult {
    int entity = 0;
    std::string targetname;
    Vec3 mins, maxs;                      // world bounds of the trigger
    float playerSpeed = 450.f, physicsSpeed = 450.f;
    std::string launchTarget;             // entity name; empty => launchDirection
    Vec3 launchDir{0, 0, 1};
    bool useExactVelocity = false;
    bool useThreshold = false;
    float lowerThreshold = 0.15f, upperThreshold = 0.30f;
    bool onlyVelocityCheck = false;
    float airCtrlSuppression = -1.f;
    bool playerInside = false;
    std::vector<int> objsInside;          // entity ids
    float cooldown = 0;
};

namespace catapult {
constexpr float kGravity = 600.f;         // Portal 2 sv_gravity
constexpr float kRetouchDelay = 0.5f;
}

} // namespace rf
