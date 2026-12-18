#pragma once
#include "universe/Universe.h"

#include <optional>
#include <string_view>

namespace cosmos {
// Registers one MoreDimensions void dimension per star system in the running level (cosmos:solar_system,
// cosmos:alpha_centauri, ...). Failures are logged.
void registerSystemDimensions();

// Dimension id MoreDimensions gave a system's dimension on the hosting server, if registered.
std::optional<int> systemDimensionId(std::string_view dimension);

// The star system shown in a dimension, matched by registered id or by name.
StarSystem const* systemInDimension(int id, std::string_view name);

// Forgets registered ids (leaving a world).
void clearSystemDimensions();
}
