#pragma once
#include "core/vfs.h"
#include <functional>
#include <string>
#include <vector>

namespace rf {
// Loads every map (or just `onlyMaps`) and everything it references through all parsers, without
// rendering. Logs a per-category summary; returns the number of problems found.
int validateInstall(Vfs& vfs, const std::vector<std::string>& onlyMaps = {});
}
