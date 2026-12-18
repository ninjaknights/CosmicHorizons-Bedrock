#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// Generates the Moon and Mars from the Cosmic Horizons data files (dimension/<planet>.json and
// worldgen/...), as Minecraft Java 1.20.1 would: density functions, multi-noise biomes, surface
// rules, ores and the two Cosmic Horizons features. Independent of Bedrock; see TerrainChunk.
namespace cosmos::worldgen {
struct TerrainChunk {
    static constexpr int minY = -64, height = 384; // The dimension's build range.
    std::vector<std::uint16_t> blocks;             // Palette indices at ((y - minY) * 16 + z) * 16 + x.
    std::vector<std::uint8_t> biomes;              // Biome indices per 4-block cell, ((y - minY) / 4 * 4 + z / 4) * 4 + x / 4.
    std::uint16_t at(int x, int y, int z) const { return blocks[std::size_t(((y - minY) * 16 + z) * 16 + x)]; }
};

class Terrain {
public:
    // root holds dimension/, worldgen/, forge/ and tags/ as in the Cosmic Horizons data folder.
    // Returns null and fills problems when the files cannot be used.
    static std::shared_ptr<Terrain const> load(std::filesystem::path const& root, std::string const& dimension, std::int64_t seed,
                                               std::vector<std::string>& problems);
    ~Terrain();

    TerrainChunk generate(int chunkX, int chunkZ) const; // Thread safe.
    std::vector<std::string> const& palette() const;     // Block names with Java states; 0 is minecraft:air.
    std::vector<std::string> const& biomeNames() const;
    int generationBottom() const; // Lowest block the noise fills.
    int surfaceHeight(int x, int z) const; // Highest solid block of a column, after surface rules.
    std::string biomeAt(int x, int y, int z) const; // Biome name at a block, as BiomeManager picks it.

    struct Data;

private:
    explicit Terrain(std::unique_ptr<Data> data);
    std::unique_ptr<Data> data;
};
}
