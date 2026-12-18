#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

class Block;

namespace cosmos {
// Registers one MoreDimensions dimension per body whose Cosmic Horizons "dimension" block names a
// dimension with terrain data in <mod>/cosmos/worldgen (cosmos:moon, cosmos:mars). Each fills its
// chunks with the ported Cosmic Horizons terrain. Failures are logged.
void registerPlanetDimensions();

// Dimension id of a registered planet dimension, or of minecraft:overworld (0).
std::optional<int> planetDimensionId(std::string_view dimension);

// Highest solid block of a column in a planet dimension with terrain data (loads the terrain if
// needed), or nothing.
std::optional<int> planetSurface(std::string const& dimension, std::uint64_t seed, int x, int z);

// The registered planet dimension (or minecraft:overworld) with this id, or "".
std::string planetDimensionName(int id);

// The Bedrock block for a Java block state "ns:name[key=value,...]" (the pack's own blocks keep
// the cosmos: prefix), or null.
::Block const* javaBlock(std::string const& javaState);

// The name the universe data uses for a dimension: minecraft:overworld for Bedrock's "Overworld",
// otherwise the dimension's own name.
std::string dimensionKey(int id, std::string const& name);

// The Cosmic Horizons biome at a block of a planet dimension with terrain data ("" when none).
// Costly: works out the climate there.
std::string planetBiome(std::string const& dimension, std::uint64_t seed, int x, int y, int z);

// Forgets registered ids and cached terrain (leaving a world).
void clearPlanetDimensions();
}
