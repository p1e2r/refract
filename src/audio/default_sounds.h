#pragma once
// Default gameplay sounds (test-chamber entities, portal gun, player) - the ONE place that maps engine events to
// soundscript names. Names are looked up at runtime in the user's own soundscripts; each event lists candidate
// names in priority order and the first one the user's files define wins. Misses are logged once.
// The table can be overridden without rebuilding: <data folder>/default_sounds.txt, lines of
//   <event key> <name1>[,<name2>...]        e.g.  floor_button_down Portal.button_down
#include "audio/audio.h"
#include <string>
#include <vector>

namespace rf {

enum class DefaultSound {
    FloorButtonDown, FloorButtonUp, PedestalButtonPress, PedestalButtonRelease,
    DoorOpen, DoorClose,
    CubePickup, CubeDrop, CubeFizzle,
    PortalOpenBlue, PortalOpenOrange, PortalFizzle, PortalAmbientLoop, PortalEnter,
    PortalGunFireBlue, PortalGunFireOrange, PortalInvalidSurface,
    PlayerLand, FootstepLeft, FootstepRight, UseDenied,
    Count
};

const char* defaultSoundKey(DefaultSound s);
const std::vector<std::string>& defaultSoundCandidates(DefaultSound s);
// First candidate the Audio's soundscripts/files know ("" if none; the miss is logged once per event).
std::string resolveDefaultSound(Audio& audio, DefaultSound s);
// Play an event sound: positional at *pos when given, otherwise 2D. Returns 0 when the event has no sound.
SoundHandle playDefaultSound(Audio& audio, DefaultSound s, const Vec3* pos = nullptr, int entity = -1, float volume = 1.f,
                             bool loop = false);
// Forget resolved names (after reloading scripts). Overrides stay.
void resetDefaultSounds();
// Read overrides (see top); returns the number of entries applied. Missing file = 0.
int loadDefaultSoundOverrides(const std::string& path);

} // namespace rf
