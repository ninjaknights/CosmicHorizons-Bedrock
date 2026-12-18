#include "integration/minecraft/Weather.h"
#include "integration/minecraft/PlanetDimension.h"
#include "universe/Universe.h"

#include "ll/api/mod/NativeMod.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/shared_types/legacy/LevelSoundEvent.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockChangeContext.h"
#include "mc/world/level/block/BlockType.h"
#include "mc/world/level/block/FallingBlock.h"
#include "mc/world/level/block/actor/BlockActorType.h"
#include "mc/world/level/block/components/BlockComponentDirectData.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/phys/AABB.h"

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace cosmos {
namespace {
// CosmosWeatherManager, FallingMeteorEntity, MeteorImpact, MeteorShardEntity, MeteorEffects and
// CosmosStructurePlacer. A meteor flies in from 420 blocks away at 24-34 degrees, 3 blocks a tick
// slowing to 1.9, trailing fire and smoke. Where it lands it digs a dent, flings some of what it
// dug, buries a meteorite of its material and size (one of Cosmic Horizons' nine structures),
// throws shards and, where there is air, starts fires. The rock and the shards are drawn by
// SpaceScene from what weatherDraw hands it.
constexpr double approach = 420, goldenAngle = glm::pi<double>() * (3 - 2.2360679774997896);
constexpr double entrySpeed = 3.0, impactSpeed = 1.9, drag = 0.01;
constexpr int idleRecheck = 200, maxAirborne = 40, launchesPerTick = 2, maxAge = 2400, strikesPerTick = 2;
constexpr float hardResistance = 1200, scatterChance = 0.1f, keptBlocks = 0.92f;
constexpr double shardGravity = 0.05;
constexpr int shardAge = 600, materials = 3;
constexpr const char* materialNames[materials] = {"carbon", "iron", "stone"};

struct EventType {
    int duration, inner, outer;
    float heavy;
    int tier(float roll) const { return roll < heavy ? 3 : roll < heavy + 0.35f ? 2 : 1; }
};
constexpr EventType shower{2400, 40, 110, 0.08f}, crash{600, 30, 80, 0.5f};

struct Launch {
    int tick;
    glm::dvec3 origin, heading;
    int tier, material;
};
struct Job {
    std::string dimension;
    std::vector<Launch> queue;
    int ticks = 0;
    bool atmosphere = false;
};
struct Meteor {
    std::string dimension;
    glm::dvec3 position, heading;
    double speed = entrySpeed;
    int tier = 1, material = 0, age = 0;
    bool atmosphere = false, done = false;
    double originY = 0;
    glm::dvec3 previous{};
    float heat = 0;
};
struct Shard {
    std::string dimension;
    glm::dvec3 position, velocity;
    int age = 0;
    bool atmosphere = false, done = false;
    int id = 0;
    glm::dvec3 previous{};
};
int shardCount = 0;

// What the renderer draws, as of the last server tick.
std::mutex drawMutex;
std::map<std::string, WeatherDraw> drawn;

std::map<std::string, std::uint64_t> nextRoll;
std::vector<Job> jobs;
std::vector<Meteor> airborne;
std::vector<Shard> shards;
std::mt19937 random{std::random_device{}()};

double uniform() { return std::uniform_real_distribution<double>(0, 1)(random); }
int below(int n) { return int(uniform() * n) % n; }
double jitter(double amount) { return (uniform() - 0.5) * 2 * amount; }
glm::dvec3 scatter(double amount) { return {jitter(amount), jitter(amount * 0.5), jitter(amount)}; }
BlockPos blockAt(glm::dvec3 p) { return {int(std::floor(p.x)), int(std::floor(p.y)), int(std::floor(p.z))}; }
Vec3 vec(glm::dvec3 p) { return {float(p.x), float(p.y), float(p.z)}; }

// Universe data names the overworld minecraft:overworld; Bedrock calls it Overworld.
std::string keyOf(Player& player) { return dimensionKey(int(player.getDimensionId()), *player.getDimension().mName); }

Job plan(std::string const& dimension, glm::dvec3 anchor, EventType const& type, MeteorWeather const& weather, double ceiling) {
    Job job{dimension, {}, 0, weather.atmosphere};
    const double azimuth = uniform() * glm::two_pi<double>();
    const double rise = std::tan(glm::radians(24 + uniform() * 10)) * approach;
    const glm::dvec3 source(anchor.x - std::cos(azimuth) * approach, std::min(anchor.y + rise, ceiling - 16), anchor.z - std::sin(azimuth) * approach);
    const int bunches = std::max(0, weather.bunches), total = bunches + std::max(0, weather.randoms);
    std::vector<glm::dvec3> slots;
    for (int i = 0; i < total; ++i) {
        const double angle = i * goldenAngle;
        const double distance = type.inner + std::sqrt((i + 0.5) / total) * (type.outer - type.inner);
        slots.push_back({anchor.x + std::cos(angle) * distance, anchor.y, anchor.z + std::sin(angle) * distance});
    }
    std::shuffle(slots.begin(), slots.end(), random);
    const int window = int(type.duration * 0.85);
    for (int i = 0; i < total; ++i) {
        const int start = int((i + uniform()) / total * window);
        if (i < bunches) {
            // A bunch shares one material; the first rock is the biggest.
            const int material = below(materials);
            const int lead = type.tier(float(uniform()));
            const auto cluster = source + scatter(30);
            int delay = start;
            const int size = std::max(1, weather.bunchSize);
            for (int k = 0; k < size; ++k) {
                const int tier = k == 0 ? lead : std::max(1, lead - below(2));
                const double angle = k * goldenAngle, offset = 4 + std::sqrt((k + 0.5) / size) * 16;
                const auto target = slots[std::size_t(i)] + glm::dvec3(std::cos(angle) * offset, 0, std::sin(angle) * offset);
                const auto origin = cluster + scatter(6);
                job.queue.push_back({delay, origin, glm::normalize(target - origin), tier, material});
                delay += 2 + int(uniform() * 4);
            }
        } else {
            const auto origin = source + scatter(45);
            job.queue.push_back({start, origin, glm::normalize(slots[std::size_t(i)] - origin), type.tier(float(uniform())), below(materials)});
        }
    }
    return job;
}

MeteorWeather const* weatherOf(std::string const& dimension) {
    for (const auto& system : universe().systems)
        for (const auto& body : system.bodies)
            if (body.landing && body.landing->dimension == dimension && body.meteors && body.meteors->timer > 0) return &*body.meteors;
    return nullptr;
}

// ---- Blocks -------------------------------------------------------------------------------------
bool liquid(Block const& block) {
    const auto& name = block.getTypeName();
    return name == "minecraft:water" || name == "minecraft:flowing_water" || name == "minecraft:lava" || name == "minecraft:flowing_lava";
}
float hardness(Block const& block) { return block.mDirectData->mDestroySpeed; }
bool hasBlockEntity(Block const& block) { return int(block.getBlockType().mBlockEntityType) != 0; }
bool solid(Block const& block) { return block.mCachedComponentData->mIsSolid; }
bool hardBlock(Block const& block) { return block.mDirectData->mExplosionResistance >= hardResistance || hardness(block) < 0; }

// What stops a meteor (ClipContext.Block.COLLIDER, fluids ignored): anything but air, liquids and
// plants that break at a touch.
bool stops(Block const& block) { return !block.isAir() && !liquid(block) && (solid(block) || hardness(block) > 0); }

// MeteorImpact.isMovable.
bool movable(Block const& block) { return !block.isAir() && !liquid(block) && !hasBlockEntity(block) && hardness(block) >= 0 && !hardBlock(block); }

Block const& air() {
    static Block const* block = javaBlock("minecraft:air");
    return *block;
}
void clear(BlockSource& region, BlockPos const& pos) {
    BlockChangeContext context{};
    region.setBlock(pos, air(), 3, nullptr, context);
}

// MeteorImpact.clearPlant: whatever grew on a block that was dug away.
void clearPlant(BlockSource& region, BlockPos const& pos) {
    const auto& block = region.getBlock(pos);
    if (block.isAir() || liquid(block) || solid(block) || hardness(block) > 0 || hasBlockEntity(block)) return;
    clear(region, pos);
}

FallingBlock const* sandBlock() {
    static FallingBlock const* sand = [] {
        const auto block = Block::tryGetFromRegistry(HashedString("minecraft:sand"));
        return block ? static_cast<FallingBlock const*>(&block->getBlockType()) : nullptr;
    }();
    return sand;
}

// MeteorImpact.launch: the block becomes a falling block thrown out and along the heading.
void launch(BlockSource& region, BlockPos const& pos, Block const& block, glm::dvec3 impact, glm::dvec3 flat) {
    const auto* sand = sandBlock();
    if (sand) sand->$startFalling(region, pos, block, false);
    const double dx = pos.x + 0.5 - impact.x, dz = pos.z + 0.5 - impact.z;
    const double length = std::sqrt(dx * dx + dz * dz);
    const double outX = length > 1e-4 ? dx / length : uniform() - 0.5, outZ = length > 1e-4 ? dz / length : uniform() - 0.5;
    const double speed = 0.25 + uniform() * 0.55;
    const Vec3 velocity(float((outX * 0.5 + flat.x * 0.9 + (uniform() - 0.5) * 0.3) * speed), float(0.45 + uniform() * 0.55),
                        float((outZ * 0.5 + flat.z * 0.9 + (uniform() - 0.5) * 0.3) * speed));
    const AABB cell(Vec3(pos.x + 0.25f, pos.y + 0.25f, pos.z + 0.25f), Vec3(pos.x + 0.75f, pos.y + 0.75f, pos.z + 0.75f));
    for (auto* actor : region.getEntities(cell, 0))
        if (actor && actor->getTypeName() == "minecraft:falling_block") const_cast<Vec3&>(actor->getPosDelta()) = velocity;
    // Nothing fell (no falling block code): the block just goes.
    if (&region.getBlock(pos) == &block) clear(region, pos);
}

// MeteorImpact.dent: an ellipsoid dug along the heading, deeper at the far end. Up to 4 + 3 per
// tier of its blocks are flung, the rest vanish, highest first.
void dent(BlockSource& region, BlockPos const& surface, glm::dvec3 impact, int tier, glm::dvec3 flat) {
    const double major = 1.8 + tier * 0.9, minor = 1.0 + tier * 0.5, depth = 0.8 + tier * 0.25;
    const glm::dvec3 center = impact + flat * (major * 0.2);
    const int reach = int(std::ceil(major)) + 1;
    std::vector<BlockPos> dug;
    for (int x = -reach; x <= reach; ++x)
        for (int y = -2; y <= 1; ++y)
            for (int z = -reach; z <= reach; ++z) {
                const BlockPos pos(surface.x + x, surface.y + y, surface.z + z);
                const double dx = pos.x + 0.5 - center.x, dz = pos.z + 0.5 - center.z, dy = pos.y + 0.5 - impact.y;
                const double along = dx * flat.x + dz * flat.z, across = -dx * flat.z + dz * flat.x;
                const double slope = 1.0 + std::clamp(along / major, -1.0, 1.0) * 0.35;
                const double scaled = dy / (depth * slope);
                if (along * along / (major * major) + across * across / (minor * minor) + scaled * scaled > 1.0) continue;
                if (region.hasChunksAt(pos, 0, false) && movable(region.getBlock(pos))) dug.push_back(pos);
            }
    std::sort(dug.begin(), dug.end(), [](BlockPos const& a, BlockPos const& b) { return a.y > b.y; });
    const int limit = 4 + tier * 3;
    int flung = 0;
    for (const auto& pos : dug) {
        const auto& block = region.getBlock(pos);
        if (flung < limit && uniform() < 0.6) {
            launch(region, pos, block, impact, flat);
            ++flung;
        } else {
            clear(region, pos);
            clearPlant(region, BlockPos(pos.x, pos.y + 1, pos.z));
        }
    }
}

// ---- Meteorites ---------------------------------------------------------------------------------
// One of data/cosmos/structures/<material>_meteor_<tier> (tools/build_packs.py writes them as JSON).
struct Structure {
    glm::ivec3 size{0};
    std::array<std::vector<Block const*>, 2> palette; // As saved, and turned a quarter (x and z axes swapped).
    std::vector<std::array<int, 4>> blocks;
};

std::string swapAxis(std::string state) {
    for (const auto& [from, to] : {std::pair{"axis=x", "axis=z"}, std::pair{"axis=z", "axis=x"}})
        if (const auto at = state.find(from); at != std::string::npos) return state.replace(at, 6, to);
    return state;
}

Structure const& structure(int material, int tier) {
    static std::map<std::string, Structure> loaded;
    const auto name = std::string(materialNames[material]) + "_meteor_" + std::to_string(tier);
    if (const auto it = loaded.find(name); it != loaded.end()) return it->second;
    auto& s = loaded[name];
    auto& logger = ll::mod::NativeMod::current()->getLogger();
    std::ifstream in(ll::mod::NativeMod::current()->getModDir() / "cosmos" / "structures" / (name + ".json"));
    const auto file = nlohmann::json::parse(in, nullptr, false);
    if (!file.is_object() || !file.contains("size") || !file.contains("palette") || !file.contains("blocks")) {
        logger.warn("Meteorite {} is missing: crashes bury nothing", name);
        return s;
    }
    s.size = {file["size"][0].get<int>(), file["size"][1].get<int>(), file["size"][2].get<int>()};
    for (const auto& entry : file["palette"]) {
        const auto state = entry.get<std::string>();
        for (int turned = 0; turned < 2; ++turned) {
            const auto* block = javaBlock(turned ? swapAxis(state) : state);
            if (!block && !turned) logger.warn("Meteorite block {} is not in the game: left out", state);
            s.palette[std::size_t(turned)].push_back(block);
        }
    }
    for (const auto& block : file["blocks"])
        s.blocks.push_back({block[0].get<int>(), block[1].get<int>(), block[2].get<int>(), block[3].get<int>()});
    return s;
}

// CosmosStructurePlacer.place: turned to the heading, centred on `position`, with BlockRotProcessor
// keeping 92% of its blocks so it looks old and broken.
void bury(BlockSource& region, BlockPos const& position, int material, int tier, glm::dvec3 flat) {
    const auto& s = structure(material, tier);
    if (s.blocks.empty()) return;
    enum { None, Clockwise, Half, Counter } rotation;
    if (std::abs(flat.x) >= std::abs(flat.z)) rotation = flat.x >= 0 ? None : Half;
    else rotation = flat.z >= 0 ? Clockwise : Counter;
    const bool swapped = rotation == Clockwise || rotation == Counter;
    const int width = swapped ? -s.size.z : s.size.x, depth = swapped ? -s.size.x : s.size.z;
    const BlockPos origin(position.x - width / 2, position.y - s.size.y / 2 + 1, position.z - depth / 2);
    const auto& palette = s.palette[swapped ? 1 : 0];
    BlockChangeContext context{};
    for (const auto& [x, y, z, state] : s.blocks) {
        if (uniform() >= keptBlocks || state < 0 || std::size_t(state) >= palette.size() || !palette[std::size_t(state)]) continue;
        // StructureTemplate.transform about the origin.
        const int rx = rotation == None ? x : rotation == Clockwise ? -z : rotation == Half ? -x : z;
        const int rz = rotation == None ? z : rotation == Clockwise ? x : rotation == Half ? -z : -x;
        const BlockPos pos(origin.x + rx, origin.y + y, origin.z + rz);
        if (pos.y < region.getMinHeight() || pos.y >= region.getMaxHeight() || !region.hasChunksAt(pos, 0, false)) continue;
        region.setBlock(pos, *palette[std::size_t(state)], 3, nullptr, context);
    }
}

// ---- Impact -------------------------------------------------------------------------------------
// MeteorEffects.fires: tries to light fires around the landing.
void fires(BlockSource& region, glm::dvec3 center, int radius, int tries) {
    static Block const* fire = javaBlock("minecraft:fire");
    if (!fire) return;
    const auto origin = blockAt(center);
    BlockChangeContext context{};
    for (int i = 0; i < tries; ++i) {
        const BlockPos pos(origin.x + below(radius * 2 + 1) - radius, origin.y + below(5) - 2, origin.z + below(radius * 2 + 1) - radius);
        if (!region.hasChunksAt(pos, 0, false) || !region.getBlock(pos).isAir()) continue;
        if (!solid(region.getBlock(BlockPos(pos.x, pos.y - 1, pos.z)))) continue;
        region.setBlock(pos, *fire, 3, nullptr, context);
    }
}

// MeteorEffects.impact: dust, embers and smoke, and a deep bang.
void effects(Level& level, Dimension& dimension, glm::dvec3 center, int tier) {
    level.spawnParticleEffect("minecraft:large_explosion", vec(center), &dimension);
    const double spread = 0.6 + tier * 0.6;
    for (int i = 0; i < 4 + tier * 3; ++i)
        level.spawnParticleEffect("minecraft:lava_particle", vec(center + glm::dvec3(jitter(spread), uniform() * 0.6, jitter(spread))), &dimension);
    for (int i = 0; i < 2 + tier * 2; ++i)
        level.spawnParticleEffect("minecraft:campfire_smoke_particle", vec(center + glm::dvec3(jitter(spread), 0.3, jitter(spread))), &dimension);
    level.playSound(SharedTypes::Legacy::LevelSoundEvent::Explode, vec(center), 2.0f + tier * 2.0f, 0.55f);
}

// MeteorImpact.strike.
void strike(Level& level, BlockSource& region, Dimension& dimension, Meteor const& meteor, BlockPos const& surface, glm::dvec3 impact) {
    const auto& ground = region.getBlock(surface);
    glm::dvec3 flat(meteor.heading.x, 0, meteor.heading.z);
    flat = glm::length(flat) > 1e-6 ? glm::normalize(flat) : glm::dvec3(1, 0, 0);
    const double major = 1.8 + meteor.tier * 0.9;
    if (!hardBlock(ground)) {
        dent(region, surface, impact, meteor.tier, flat);
        if (uniform() >= scatterChance) {
            const auto buried = blockAt(impact + flat * (major * 0.45));
            bury(region, BlockPos(buried.x, buried.y + 1 - meteor.tier, buried.z), meteor.material, meteor.tier, flat);
        }
    }
    const glm::dvec3 center = impact + glm::dvec3(0, 0.5, 0);
    // MeteorShardEntity.debris: 1-2, 3-4 or 5-7 shards, outwards and along the heading.
    const int count = meteor.tier == 1 ? 1 + below(2) : meteor.tier == 2 ? 3 + below(2) : 5 + below(3);
    for (int i = 0; i < count; ++i) {
        const double azimuth = uniform() * glm::two_pi<double>(), speed = 0.3 + uniform() * 0.5;
        const glm::dvec3 velocity(std::cos(azimuth) * speed + flat.x * 0.5, 0.5 + uniform() * 0.5, std::sin(azimuth) * speed + flat.z * 0.5);
        const auto start = center + glm::dvec3(0, 0.5, 0);
        shards.push_back({meteor.dimension, start, velocity, 0, meteor.atmosphere, false, shardCount++, start});
    }
    effects(level, dimension, center, meteor.tier);
    if (meteor.atmosphere) fires(region, center, 2 + meteor.tier * 2, 3 + meteor.tier * 3);
}

// Where a path from `from` to `to` first meets something solid, sampled every quarter block.
// Unloaded ground holds the meteor back (`hold`) once it is low enough to hit it.
struct Hit {
    BlockPos block;
    glm::dvec3 point;
};
std::optional<Hit> trace(BlockSource& region, glm::dvec3 from, glm::dvec3 to, bool& hold) {
    const int steps = std::max(1, int(std::ceil(glm::length(to - from) * 4)));
    const double low = region.getMinHeight() + (region.getMaxHeight() - region.getMinHeight()) * 0.5;
    for (int i = 1; i <= steps; ++i) {
        const auto at = from + (to - from) * (double(i) / steps);
        if (at.y >= region.getMaxHeight() || at.y < region.getMinHeight()) continue;
        const auto pos = blockAt(at);
        if (!region.hasChunksAt(pos, 0, false)) {
            if (at.y < low) hold = true;
            return std::nullopt;
        }
        if (stops(region.getBlock(pos))) return Hit{pos, at};
    }
    return std::nullopt;
}
}

void updateWeather(Level& level, std::uint64_t tick) {
    // Players and a block source per Cosmic Horizons dimension that has meteors.
    struct Here {
        std::vector<Player*> players;
        BlockSource* region{};
        Dimension* dimension{};
    };
    std::map<std::string, Here> here;
    level.forEachPlayer([&](Player& player) {
        const auto name = keyOf(player);
        if (!weatherOf(name)) return true;
        auto& entry = here[name];
        entry.players.push_back(&player);
        entry.region = &player.getDimensionBlockSource();
        entry.dimension = &player.getDimension();
        return true;
    });

    for (auto& [name, entry] : here) {
        const auto* weather = weatherOf(name);
        auto due = nextRoll.find(name);
        const bool first = due == nextRoll.end();
        if (!first && tick < due->second) continue;
        nextRoll[name] = tick + std::uint64_t(weather->timer > 0 ? weather->timer : idleRecheck);
        if (first) continue; // The first visit only sets the timer.
        auto* player = entry.players[std::size_t(uniform() * entry.players.size()) % entry.players.size()];
        const auto& p = player->getPosition();
        const glm::dvec3 anchor(std::floor(p.x), std::floor(p.y), std::floor(p.z));
        const double ceiling = entry.region->getMaxHeight();
        auto& logger = ll::mod::NativeMod::current()->getLogger();
        if (uniform() < weather->shower) {
            jobs.push_back(plan(name, anchor, shower, *weather, ceiling));
            logger.info("A meteor shower begins in {}", name);
        }
        if (uniform() < weather->crash) {
            jobs.push_back(plan(name, anchor, crash, *weather, ceiling));
            logger.info("Meteors are falling in {}", name);
        }
    }

    // Launch what is due, two a tick and at most 40 in the air.
    int budget = launchesPerTick;
    for (auto& job : jobs) {
        if (!here.contains(job.dimension)) {
            job.queue.clear();
            continue;
        }
        for (auto it = job.queue.begin(); it != job.queue.end() && budget > 0 && int(airborne.size()) < maxAirborne;) {
            if (it->tick > job.ticks) {
                ++it;
                continue;
            }
            airborne.push_back({job.dimension, it->origin, it->heading, entrySpeed, it->tier, it->material, 0, job.atmosphere, false,
                                it->origin.y, it->origin, 0});
            it = job.queue.erase(it);
            --budget;
        }
        ++job.ticks;
    }
    std::erase_if(jobs, [](Job const& job) { return job.queue.empty(); });

    // Fly: slow from 3 to 1.9 blocks a tick, trail fire and smoke, land on the first solid block.
    // Landings are heavy: two a tick, the rest wait a tick.
    int strikes = 0;
    for (auto& meteor : airborne) {
        const auto found = here.find(meteor.dimension);
        if (found == here.end() || ++meteor.age > maxAge) {
            meteor.done = true;
            continue;
        }
        auto& region = *found->second.region;
        auto& dimension = *found->second.dimension;
        meteor.previous = meteor.position;
        const auto from = meteor.position;
        const auto to = from + meteor.heading * meteor.speed;
        if (to.y < region.getMinHeight()) {
            meteor.done = true;
            continue;
        }
        bool hold = false;
        if (const auto hit = trace(region, from, to, hold)) {
            if (++strikes > strikesPerTick) continue;
            strike(level, region, dimension, meteor, hit->block, hit->point);
            meteor.done = true;
            continue;
        }
        if (hold) continue;
        meteor.speed = std::max(impactSpeed, meteor.speed - drag);
        meteor.position = to;
        // MeteorRenderData: how far down through the air it has come, origin to sea level.
        const double seaLevel = double(dimension.mSeaLevel);
        meteor.heat = meteor.atmosphere ? float(std::clamp((meteor.originY - to.y) / std::max(1.0, meteor.originY - seaLevel), 0.0, 1.0)) : 0.0f;
        level.spawnParticleEffect("minecraft:mobflame_single", vec(to), &dimension);
        if (meteor.age % 2 == 0) level.spawnParticleEffect("minecraft:campfire_smoke_particle", vec(to), &dimension);
    }
    std::erase_if(airborne, [](Meteor const& meteor) { return meteor.done; });

    // MeteorShardEntity.tick: shards arc out under gravity, smoking (burning where there is air),
    // and puff out where they land.
    for (auto& shard : shards) {
        const auto found = here.find(shard.dimension);
        if (found == here.end() || ++shard.age > shardAge) {
            shard.done = true;
            continue;
        }
        auto& region = *found->second.region;
        auto& dimension = *found->second.dimension;
        shard.previous = shard.position;
        shard.velocity.y -= shardGravity;
        const auto to = shard.position + shard.velocity;
        if (to.y < region.getMinHeight()) {
            shard.done = true;
            continue;
        }
        bool hold = false;
        if (const auto hit = trace(region, shard.position, to, hold)) {
            level.spawnParticleEffect("minecraft:basic_smoke_particle", vec(hit->point), &dimension);
            if (shard.atmosphere && uniform() < 0.35) fires(region, hit->point, 1, 2);
            shard.done = true;
            continue;
        }
        if (hold) continue;
        shard.position = to;
        if (shard.age % 2 == 0) {
            level.spawnParticleEffect("minecraft:basic_smoke_particle", vec(to), &dimension);
            if (shard.atmosphere) level.spawnParticleEffect("minecraft:basic_flame_particle", vec(to), &dimension);
        }
    }
    std::erase_if(shards, [](Shard const& shard) { return shard.done; });

    std::map<std::string, WeatherDraw> next;
    for (const auto& meteor : airborne)
        next[meteor.dimension].meteors.push_back({meteor.previous, meteor.position, meteor.heading, meteor.material, meteor.tier, meteor.heat});
    for (const auto& shard : shards)
        next[shard.dimension].shards.push_back({shard.previous, shard.position, shard.age, 1 + (shard.id % 7) * 0.15});
    for (auto& [name, draw] : next) draw.tick = tick;
    std::scoped_lock lock(drawMutex);
    drawn = std::move(next);
}

WeatherDraw weatherDraw(std::string const& dimension) {
    std::scoped_lock lock(drawMutex);
    const auto it = drawn.find(dimension);
    return it == drawn.end() ? WeatherDraw{} : it->second;
}

bool startMeteors(Player& player, bool heavy) {
    const auto name = keyOf(player);
    const auto* weather = weatherOf(name);
    if (!weather) return false;
    const auto& p = player.getPosition();
    jobs.push_back(plan(name, {std::floor(p.x), std::floor(p.y), std::floor(p.z)}, heavy ? crash : shower, *weather,
                        player.getDimensionBlockSource().getMaxHeight()));
    return true;
}

void clearWeather() {
    nextRoll.clear();
    jobs.clear();
    airborne.clear();
    shards.clear();
    std::scoped_lock lock(drawMutex);
    drawn.clear();
}
}
