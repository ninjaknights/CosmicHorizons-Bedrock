#pragma once
#include "universe/Universe.h"

#include <cstdint>
#include <string>

class Level;

namespace cosmos {
// Cosmic Horizons auroras show over the biomes their body lists (AuroraBlend.inBiome). The local
// server works out, twice a second, whether the local player stands in one; the sky pass reads it.
void updateAuroras(::Level& level, std::uint64_t tick);
void clearAuroras();
bool auroraBiomeHere();

// /aurora show: every night wherever a body has one, whatever the biome or day. /aurora auto: as
// Cosmic Horizons does.
void setAuroraAlways(bool always);
bool auroraAlways();

// The aurora of the body a dimension is (minecraft:overworld is Earth), or null.
AuroraWeather const* auroraOf(std::string const& dimension);
}
