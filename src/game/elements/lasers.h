#pragma once
// Thermal discouragement beams: env_portal_laser emitters, prop_laser_catcher / prop_laser_relay targets (clean-room).
#include "core/math.h"
#include <string>
#include <vector>

namespace rf {

struct BeamSegment;

struct Laser {
    int entity = 0;
    std::string targetname;
    Vec3 origin, f, l, u;                 // emitter frame (f = beam direction)
    bool on = true;
    std::vector<BeamSegment> segs;        // whole beam: portal hops and redirection-cube re-emits
    std::vector<int> reflectors;          // SimObject entity ids of redirection cubes currently lit by this beam
};

struct LaserTarget {
    int entity = 0;
    std::string targetname;
    bool relay = false;                   // prop_laser_relay (beam passes) vs prop_laser_catcher (beam stops)
    Vec3 origin, f, u;
    Vec3 center;                          // catch point
    float radius = 0;
    bool powered = false;
};

// Tunables (inches, seconds). Measured by eye from the game; see README "assumptions".
namespace laser {
constexpr float kMaxLength = 16384.f;
constexpr int kMaxPortalHops = 8;
constexpr int kMaxReflections = 16;
constexpr float kCatcherRadius = 22.f;    // beam must pass this close to the catcher lens centre
constexpr float kCatcherDepth = 12.f;     // lens centre in front of the entity origin (along its forward)
constexpr float kRelayRadius = 18.f;      // relay ring radius around its vertical axis
constexpr float kRelayLow = 8.f, kRelayHigh = 72.f;
constexpr float kPlayerDps = 60.f;
constexpr float kPlayerPush = 220.f;      // in/s sideways shove out of the beam
}

} // namespace rf
