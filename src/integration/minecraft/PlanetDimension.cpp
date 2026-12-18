#include "integration/minecraft/PlanetDimension.h"
#include "universe/Universe.h"
#include "worldgen/Terrain.h"

#include "ll/api/mod/NativeMod.h"
#include "mc/common/Brightness.h"
#include "mc/deps/core/math/Color.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/ChunkPos.h"
#include "mc/world/level/DimensionConversionData.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/LevelSeed64.h"
#include "mc/world/level/biome/source/FixedBiomeSource.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockVolume.h"
#include "mc/world/level/chunk/ChunkState.h"
#include "mc/world/level/chunk/DirtyTicksCounter.h"
#include "mc/world/level/chunk/LevelChunk.h"
#include "mc/world/level/chunk/SubChunk.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/dimension/DimensionArguments.h"
#include "mc/world/level/dimension/DimensionBrightnessRamp.h"
#include "mc/world/level/dimension/IClientDimensionExtensions.h"
#include "mc/world/level/dimension/OverworldBrightnessRamp.h"
#include "mc/world/level/dimension/VanillaDimensions.h"
#include "mc/world/level/levelgen/flat/FlatWorldGenerator.h"
#include "mc/world/level/levelgen/structure/StructureFeatureRegistry.h"
#include "mc/world/level/levelgen/v1/ChunkLocalNoiseCache.h"
#include "mc/world/level/levelgen/v2/ChunkGeneratorStructureState.h"
#include "mc/world/level/storage/LevelData.h"
#include "more_dimensions/api/dimension/CustomDimensionManager.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <exception>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace cosmos {
namespace {
std::mutex mutex;
std::map<std::string, int, std::less<>> ids;
// Terrain per dimension and seed: loading reads and links every density function once.
std::map<std::pair<std::string, std::uint64_t>, std::shared_ptr<worldgen::Terrain const>> terrains;

std::filesystem::path worldgenRoot() { return ll::mod::NativeMod::current()->getModDir() / "cosmos" / "worldgen"; }

// "cosmos:moon" -> "moon": the data file is dimension/<path>.json.
std::string dimensionPath(std::string_view dimension) {
    const auto colon = dimension.find(':');
    return std::string(colon == std::string_view::npos ? dimension : dimension.substr(colon + 1));
}

bool hasTerrain(std::string_view dimension) {
    std::error_code error;
    return std::filesystem::is_regular_file(worldgenRoot() / "dimension" / (dimensionPath(dimension) + ".json"), error);
}

std::shared_ptr<worldgen::Terrain const> terrainFor(std::string const& dimension, std::uint64_t seed) {
    auto& logger = ll::mod::NativeMod::current()->getLogger();
    std::scoped_lock lock(mutex);
    auto& slot = terrains[{dimension, seed}];
    if (slot) return slot;
    std::vector<std::string> problems;
    const auto start = std::chrono::steady_clock::now();
    try {
        slot = worldgen::Terrain::load(worldgenRoot(), dimensionPath(dimension), std::int64_t(seed), problems);
    } catch (const std::exception& error) {
        problems.push_back(error.what());
    }
    for (const auto& problem : problems) logger.warn("Terrain {}: {}", dimension, problem);
    if (!slot) logger.error("No terrain for {}: its chunks stay empty", dimension);
    else
        logger.info("Loaded the {} terrain in {} ms ({} block states, {} biomes)", dimension,
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count(),
                    slot->palette().size(), slot->biomeNames().size());
    return slot;
}

// Java block state "ns:name[key=value,...]" -> the Bedrock block. Vanilla blocks Bedrock names
// differently are renamed; the pack's own states carry the cosmos: prefix.
Block const* bedrockBlock(std::string const& javaState) {
    std::string name = javaState;
    Block::BlockStatesType states;
    if (const auto open = javaState.find('['); open != std::string::npos) {
        name = javaState.substr(0, open);
        const auto close = javaState.find(']', open);
        std::string_view list(javaState.data() + open + 1, (close == std::string::npos ? javaState.size() : close) - open - 1);
        while (!list.empty()) {
            const auto comma = list.find(',');
            const auto pair = list.substr(0, comma);
            if (const auto equals = pair.find('='); equals != std::string_view::npos) {
                std::string key(pair.substr(0, equals));
                if (key == "axis" && !name.starts_with("cosmos:")) key = "pillar_axis"; // Logs, deepslate, basalt.
                states.emplace_back(name.starts_with("cosmos:") ? "cosmos:" + key : key, std::string(pair.substr(equals + 1)));
            }
            if (comma == std::string_view::npos) break;
            list.remove_prefix(comma + 1);
        }
    }
    static const std::map<std::string, std::string, std::less<>> renamed{
        {"minecraft:magma_block", "minecraft:magma"},
        {"minecraft:snow_block", "minecraft:snow"},
    };
    if (const auto it = renamed.find(name); it != renamed.end()) name = it->second;
    if (!states.empty())
        if (auto block = Block::tryGetFromRegistry(HashedString(name), states)) return block.as_ptr();
    if (auto block = Block::tryGetFromRegistry(HashedString(name))) return block.as_ptr();
    return nullptr;
}

// MoreDimensions' own helper is not exported: a generated chunk counts as unchanged, so it is
// regenerated instead of saved until a player edits it.
void markChunkAsSaved(LevelChunk& chunk) {
    const auto reset = [](DirtyTicksCounter& counter) {
        counter.totalTime = INT_MIN;
        counter.lastChange = 0;
    };
    for (auto& counter : chunk.mFullChunkDirtyTicksCounters) reset(*counter);
    for (auto& subChunk : *chunk.mSubChunks) reset(*subChunk.mDirtyTicksCounter);
    reset(*chunk.mChunkActorsDirtyTicksCounter);
}

class PlanetGenerator : public FlatWorldGenerator {
    std::string name;
    std::shared_ptr<worldgen::Terrain const> terrain;
    std::atomic<bool> reported{};
    std::vector<Block const*> blocks; // Per terrain palette index.

public:
    PlanetGenerator(Dimension& dimension, uint seed, Json::Value const& options, std::shared_ptr<worldgen::Terrain const> source)
    : FlatWorldGenerator(dimension, seed, options), name(dimension.mName), terrain(std::move(source)) {
        // Created once here: loadChunk runs on several worker threads at once.
        mBiomeSource = std::make_unique<FixedBiomeSource>(*mBiome);
        if (!terrain) return;
        auto& logger = ll::mod::NativeMod::current()->getLogger();
        Block const* air = bedrockBlock("minecraft:air");
        Block const* fallback = bedrockBlock("minecraft:stone");
        for (const auto& state : terrain->palette()) {
            Block const* block = bedrockBlock(state);
            if (!block) {
                logger.warn("Terrain block {} is not in the game (is the Cosmic Horizons pack loaded?): using stone", state);
                block = state == "minecraft:air" ? air : fallback;
            }
            blocks.push_back(block);
        }
    }

    void loadChunk(LevelChunk& chunk, bool) override {
        const auto& prototype = *mPrototype;
        // The flat prototype only spans the flat layers (16 blocks from the bottom), so the
        // terrain volume covers the whole dimension instead: y -64 to 319, as registered.
        constexpr int height = worldgen::TerrainChunk::height;
        constexpr int bottom = worldgen::TerrainChunk::minY;
        if (terrain && !blocks.empty()) {
            const auto position = *chunk.mPosition;
            const auto generated = terrain->generate(position.x, position.z);
            std::vector<Block const*> column(std::size_t(16 * 16 * height), blocks[0]);
            for (int x = 0; x < 16; ++x)
                for (int z = 0; z < 16; ++z) {
                    Block const** out = column.data() + std::size_t((x * 16 + z) * height);
                    for (int i = 0; i < height; ++i) out[i] = blocks[generated.at(x, bottom + i, z)];
                }
            BlockVolume volume = prototype;
            volume.mBlocks = {column.data(), column.data() + column.size()};
            volume.mWidth = 16;
            volume.mDepth = 16;
            volume.mHeight = uint(height);
            volume.mDimensionBottom = bottom;
            chunk.setBlockVolume(volume, 0);
            if (!reported.exchange(true)) {
                std::size_t solid = 0;
                for (auto* block : column) solid += block != blocks[0];
                ll::mod::NativeMod::current()->getLogger().info("Generating {}: chunk {} {} has {} solid blocks (prototype {} high from y {})", name,
                                                                position.x, position.z, solid, height, bottom);
            }
        } else {
            if (!reported.exchange(true))
                ll::mod::NativeMod::current()->getLogger().warn("Generating {} without terrain: flat chunks", name);
            chunk.setBlockVolume(prototype, 0);
        }
        chunk.recomputeHeightMap(false);
        DividedPos2d<4> dividedPos;
        ChunkLocalNoiseCache noiseCache(dividedPos, 8);
        mBiomeSource->fillBiomes(chunk, &noiseCache);
        markChunkAsSaved(chunk);
        auto state = ChunkState::Generating;
        chunk.mLoadState->compare_exchange_weak(state, ChunkState::Generated);
    }
};

// The fog colour of a planet's biomes (Cosmic Horizons biome "effects"), black if none.
mce::Color biomeFog(std::string_view dimension) {
    std::error_code error;
    const auto folder = worldgenRoot() / "worldgen" / "biome" / std::string(dimensionPath(dimension));
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        if (it->path().extension() != ".json") continue;
        std::ifstream in(it->path());
        const auto biome = nlohmann::json::parse(in, nullptr, false);
        if (!biome.is_object() || !biome.contains("effects") || !biome["effects"].contains("fog_color")) continue;
        const auto rgb = biome["effects"]["fog_color"].get<std::uint32_t>();
        return mce::Color{float((rgb >> 16) & 255) / 255, float((rgb >> 8) & 255) / 255, float(rgb & 255) / 255, 1.0f};
    }
    return mce::Color{0.0f, 0.0f, 0.0f, 1.0f};
}

bool hasAir(std::string_view dimension) {
    for (const auto& system : universe().systems)
        for (const auto& body : system.bodies)
            if (body.landing && body.landing->dimension == dimension) return body.sky && body.sky->air;
    return false;
}

class PlanetDimension : public Dimension {
    mce::Color mFogBase;
    bool mAir;

public:
    PlanetDimension(std::string const& name, more_dimensions::DimensionFactoryInfo const& info)
    : Dimension(DimensionArguments(std::move(info.arguments), info.dimId, DimensionHeightRange{-64, 320}, name)) {
        mDefaultBrightness->sky = Brightness::MAX();
        mSeaLevel = 63;
        mHasWeather = false;
        mDimensionBrightnessRamp = std::make_unique<OverworldBrightnessRamp>();
        mDimensionBrightnessRamp->buildBrightnessRamp();
        mFogBase = biomeFog(name);
        mAir = hasAir(name);
    }

    // Airless bodies have black fog (their biomes' fog_color is 0). Mars: the Cosmic Horizons
    // DimensionSpecialEffects formula, dusk-blue near sunrise and sunset.
    mce::Color getBrightnessDependentFogColor(mce::Color const&, float brightness) const override {
        if (!mAir) return mce::Color{0.0f, 0.0f, 0.0f, 1.0f};
        const float red = brightness * 0.94f + 0.06f, green = red, blue = brightness * 0.91f + 0.09f;
        const float blend = (1 - std::abs(brightness * 2 - 1)) * 0.5f;
        const auto lerp = [blend](float a, float b) { return a + (b - a) * blend; };
        return mce::Color{lerp(mFogBase.r * red, 0.55f * red), lerp(mFogBase.g * green, 0.78f * green), lerp(mFogBase.b * blue, 1.0f * blue), 1.0f};
    }

    static CompoundTag generateNewData() { return {}; }

    std::unique_ptr<WorldGenerator> createGenerator(br::worldgen::StructureSetRegistry const&) override {
        const auto seed = mLevel.getSeed();
        auto generator = std::make_unique<PlanetGenerator>(*this, seed, mLevel.getLevelData().mFlatWorldOptions,
                                                           terrainFor(mName, mLevel.getLevelSeed64().mValue));
        generator->mStructureFeatureRegistry->mGeneratorState =
            br::worldgen::ChunkGeneratorStructureState::createFlat(seed, generator->getBiomeSource(), {});
        return generator;
    }

    // Chunk upgrades convert chunks saved by older game versions. These dimensions only ever hold
    // chunks of this version (MoreDimensions does not export its wrappers for them either).
    void upgradeLevelChunk(ChunkSource&, LevelChunk&, LevelChunk&) override {}
    void fixWallChunk(ChunkSource&, LevelChunk&) override {}
    bool levelChunkNeedsUpgrade(LevelChunk const&) const override { return false; }
    void _upgradeOldLimboEntity(CompoundTag&, ::LimboEntitiesVersion) override {}
    std::unique_ptr<ChunkSource> _wrapStorageForVersionCompatibility(std::unique_ptr<ChunkSource> source, ::StorageVersion) override {
        return source;
    }
    Vec3 translatePosAcrossDimension(Vec3 const& from, DimensionType fromId) const override {
        Vec3 to;
        VanillaDimensions::convertPointBetweenDimensions(from, to, fromId, mId, mLevel.getDimensionConversionData());
        constexpr auto limit = 32000000.0f - 128.0f;
        to.x = std::clamp(to.x, -limit, limit);
        to.z = std::clamp(to.z, -limit, limit);
        return to;
    }
    // No clouds on airless or thin-aired bodies: far out of view.
    short getCloudHeight() const override { return 30000; }
};
}

void registerPlanetDimensions() {
    auto& logger = ll::mod::NativeMod::current()->getLogger();
    {
        std::scoped_lock lock(mutex);
        ids["minecraft:overworld"] = 0;
    }
    std::set<std::string> done;
    for (const auto& system : universe().systems)
        for (const auto& body : system.bodies) {
            if (!body.landing || body.landing->dimension.starts_with("minecraft:") || !done.insert(body.landing->dimension).second) continue;
            const auto& dimension = body.landing->dimension;
            if (!hasTerrain(dimension)) continue; // Not ported yet: the body stays a model in space.
            try {
                const int id = more_dimensions::CustomDimensionManager::getInstance().addDimension<PlanetDimension>(dimension);
                {
                    std::scoped_lock lock(mutex);
                    ids[dimension] = id;
                }
                logger.info("Registered dimension {} ({}) with id {}", dimension, body.name, id);
            } catch (const std::exception& error) {
                logger.error("Could not register {}: {}", dimension, error.what());
            }
        }
}

std::optional<int> planetDimensionId(std::string_view dimension) {
    std::scoped_lock lock(mutex);
    const auto it = ids.find(dimension);
    if (it == ids.end()) return std::nullopt;
    return it->second;
}

std::optional<int> planetSurface(std::string const& dimension, std::uint64_t seed, int x, int z) {
    if (!hasTerrain(dimension)) return std::nullopt;
    const auto terrain = terrainFor(dimension, seed);
    if (!terrain) return std::nullopt;
    return terrain->surfaceHeight(x, z);
}

Block const* javaBlock(std::string const& javaState) { return bedrockBlock(javaState); }

std::string dimensionKey(int id, std::string const& name) {
    if (id == 0) return "minecraft:overworld";
    auto key = planetDimensionName(id);
    return key.empty() ? name : key;
}

std::string planetBiome(std::string const& dimension, std::uint64_t seed, int x, int y, int z) {
    if (!hasTerrain(dimension)) return {};
    const auto terrain = terrainFor(dimension, seed);
    return terrain ? terrain->biomeAt(x, y, z) : std::string();
}

std::string planetDimensionName(int id) {
    std::scoped_lock lock(mutex);
    for (const auto& [name, registered] : ids)
        if (registered == id) return name;
    return {};
}

void clearPlanetDimensions() {
    std::scoped_lock lock(mutex);
    ids.clear();
    terrains.clear();
}
}
