#include "integration/minecraft/Storms.h"
#include "integration/minecraft/PlanetDimension.h"
#include "integration/minecraft/Ship.h"
#include "universe/Universe.h"

#include "ll/api/mod/NativeMod.h"
#include "mc/deps/core/math/Vec2.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/deps/ecs/gamerefs_entity/GameRefsEntity.h"
#include "mc/deps/game_refs/OwnerPtr.h"
#include "mc/deps/ecs/gamerefs_entity/EntityContext.h"
#include "mc/deps/shared_types/legacy/LevelSoundEvent.h"
#include "mc/deps/shared_types/legacy/actor/ActorDamageCause.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/ActorCategory.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/actor/ActorFactory.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/Tick.h"
#include "mc/world/level/BlockDestroySound.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockChangeContext.h"
#include "mc/world/level/block/BlockType.h"
#include "mc/world/level/block/actor/BlockActorType.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/phys/AABB.h"

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <unordered_map>

namespace cosmos {
namespace {
using storm::Kind;
constexpr double nan = std::numeric_limits<double>::quiet_NaN();
// CosmosStormManager
constexpr int idleRecheck = 200, maxActive = 2;
constexpr double nearFraction = 0.45, farFraction = 0.8;
// Bedrock simulates a few chunks around players; storms come from inside what is loaded.
constexpr double stormRange = 96;
// StormEntity
constexpr double despawnRange = 450, leash = 0.85, guidePull = 0.03;
constexpr float turnLimit = 0.003f, turnEase = 0.02f, blockedTurn = 0.35f;
constexpr int sampleInterval = 4, carveLimit = 40000;
// StormSurface
constexpr double groundRise = 0.35, groundFall = 0.08;
constexpr int groundSamples = 8;
// StormImpact
constexpr double crater = 1.5, eye = 1.5, maxSpin = 1.4, maxLift = 0.7, sneakResist = 0.45, loosePull = 1.4, shockRange = 1.8,
                 hurtShare = 0.8, swirlSpeed = 0.8, swirlLift = 0.6, swirlDecay = 0.8, inwardSpeed = 0.2, orbitMin = 0.7, orbitSpan = 0.8,
                 throwSpeed = 0.55, throwReach = 4.0, hurlSwirl = 0.8, updraft = 0.5, liftCeiling = 0.2, blendMin = 0.06, blendGain = 0.3,
                 blendMax = 0.45, groundKick = 0.32, preReach = 0.35, fallRange = 0.6;
constexpr float pullStart = 0.6f, preForce = 0.35f, safeFall = 12, doubleStrike = 0.3f;
constexpr int craterPasses = 5, pullEvery = 2;

std::mt19937 random{std::random_device{}()};
double uniform() { return std::uniform_real_distribution<double>(0, 1)(random); }

// StormVisual: what the funnels show of the world around them.
constexpr float trailLean = 0.06f, bowLean = 0.02f, bowRate = 0.004f, tiltMin = 0.03f, tiltMax = 0.1f, leanEase = 0.03f;
constexpr int paletteInterval = 20, paletteSize = 8, samplesPerFunnel = 6, probeDepth = 6, seedBoost = 8;
constexpr float paletteDecay = 0.85f, paletteDrop = 0.15f, groundEase = 0.04f, groundGrit = 0.2f, groundDark = 0.8f;
constexpr double sampleSpread = 2.2;
const glm::vec3 dustColor(0.34f, 0.29f, 0.24f);
// Bolts light up funnels this close, for eight ticks (StormRenderHandler.strike).
constexpr double strikeRange = 110, strikeTicks = 8;
struct Look {
    std::optional<glm::dvec2> lean;
    glm::dvec2 trail{0};
    std::array<glm::vec3, storm::maxFunnels> ground, groundTarget;
    std::array<bool, storm::maxFunnels> seen{};
    std::array<std::optional<glm::dvec3>, storm::maxFunnels> last;
    std::map<std::string, float> weights; // By texture.
    Look() { ground.fill(dustColor), groundTarget.fill(dustColor); }
};
struct Bolt {
    std::string dimension;
    glm::dvec3 at;
    std::uint64_t tick;
};
std::vector<Bolt> bolts;

struct Storm {
    int id;
    std::string dimension;
    Kind kind;
    int variant;
    std::int64_t start, end;
    glm::vec3 tint;
    glm::dvec3 position;
    glm::dvec2 heading;
    float turn = 0, aim = 0;
    double anchor = nan, anchorTarget = nan;
    std::array<double, storm::maxFunnels> ground, groundTarget;
    std::array<bool, storm::maxFunnels> touched{};
    std::unordered_map<std::int64_t, int> carved;
    std::optional<glm::dvec3> guide;
    int ticks = 0;
    Look look;
};
std::vector<Storm> storms;
std::map<std::string, std::uint64_t> nextRoll;
int nextId = 1;

std::mutex feedMutex;
std::map<std::string, StormDraw> feed;

StormWeather const* weatherOf(std::string const& dimension) {
    for (const auto& system : universe().systems)
        for (const auto& body : system.bodies)
            if (body.landing && body.landing->dimension == dimension && body.storms) return &*body.storms;
    return nullptr;
}

double surface(BlockSource& region, double x, double z) {
    const int bx = int(std::floor(x)), bz = int(std::floor(z));
    if (!region.hasChunksAt(BlockPos(bx, 0, bz), 0, false)) return nan;
    return region.getAboveTopSolidBlock(bx, bz, false, false);
}

// StormSurface.sample: the centre and two rings around it, averaged.
double sample(BlockSource& region, double x, double z, double footprint) {
    const double center = surface(region, x, z);
    if (std::isnan(center)) return nan;
    double total = center;
    int count = 1;
    for (int ring = 1; ring <= 2; ++ring)
        for (int i = 0; i < groundSamples; ++i) {
            const double angle = i * glm::two_pi<double>() / groundSamples;
            const double h = surface(region, x + std::cos(angle) * footprint * ring * 0.5, z + std::sin(angle) * footprint * ring * 0.5);
            if (std::isnan(h)) continue;
            total += h;
            ++count;
        }
    return total / count;
}

double ease(double current, double target) {
    if (std::isnan(target)) return current;
    if (std::isnan(current)) return target;
    return current + (target - current) * (target > current ? groundRise : groundFall);
}

int funnels(Storm const& s) { return storm::funnelCount(s.kind, s.variant); }
storm::Type const& part(Storm const& s, int i) { return storm::type(storm::funnelKind(s.kind, s.variant, i)); }

glm::dvec3 funnelBase(Storm const& s, int i, std::uint64_t time) {
    const auto offset = storm::layout(funnels(s), i, double(time) - double(s.start), s.id);
    const double y = std::isnan(s.ground[i]) ? s.position.y : s.ground[i];
    return {s.position.x + offset.x, y, s.position.z + offset.y};
}

storm::Life lifeOf(Storm const& s, int i, std::uint64_t time) { return storm::lifeAt(double(time), s.start, s.end, s.id, i, funnels(s)); }

double nearestFunnelSquared(Storm const& s, std::uint64_t time, double x, double z) {
    double best = std::numeric_limits<double>::max();
    for (int i = 0; i < funnels(s); ++i) {
        const auto base = funnelBase(s, i, time);
        best = std::min(best, (base.x - x) * (base.x - x) + (base.z - z) * (base.z - z));
    }
    return best;
}

bool movable(Actor& actor) {
    if (actor.getVehicle() || !actor.isAlive()) return false;
    if (isShip(actor)) return false;
    if (actor.isPlayer()) return !actor.isCreative() && !actor.isSpectator();
    const auto& type = actor.getTypeName();
    return actor.hasCategory(ActorCategory::Mob) || actor.hasCategory(ActorCategory::Item) || actor.hasCategory(ActorCategory::Boat) ||
           actor.hasCategory(ActorCategory::Minecart) || type == "minecraft:falling_block";
}

void push(Actor& actor, Vec3 velocity) {
    const_cast<Vec3&>(actor.getPosDelta()) = velocity;
    // Players move themselves: tell their client like a knockback.
    if (actor.isPlayer()) actor.sendMotionPacketIfNeeded();
}

// StormImpact.pull: suction and swirl on everything movable around a funnel.
void pull(BlockSource& region, storm::Type const& type, glm::dvec3 at, storm::Life const& life) {
    if (type.pull <= 0 || life.reach < pullStart) return;
    const double lift =
        life.grounded() ? 1.0 : preForce + (1.0 - preForce) * storm::smooth((life.reach - pullStart) / (storm::touchdown - pullStart));
    const double range = type.reach() * (1.0 + preReach * (1.0 - lift));
    const double core = type.core();
    const double force = type.pull * life.thin * life.fade * lift;
    const double ceiling = type.height * liftCeiling;
    const AABB box(Vec3(float(at.x - range), float(at.y - 2), float(at.z - range)),
                   Vec3(float(at.x + range), float(at.y + type.height * 0.5), float(at.z + range)));
    for (auto* actor : region.getEntities(box, 0)) {
        if (!actor || !movable(*actor)) continue;
        const auto& p = actor->getPosition();
        const double dx = at.x - p.x, dz = at.z - p.z;
        const double distance = std::sqrt(dx * dx + dz * dz);
        if (distance > range || distance < 1e-3) continue;
        const double falloff = 1.0 - distance / range;
        const double edge = std::clamp(falloff * 3.0, 0.0, 1.0);
        const double resist = actor->isSneaking() ? sneakResist : 1.0;
        const double weight = (actor->hasCategory(ActorCategory::Mob) ? 1.0 : loosePull) * resist;
        const double ix = dx / distance, iz = dz / distance;
        const double peak = distance < core ? distance / core : std::pow(core / distance, swirlDecay);
        const double nearCore = std::clamp(1.0 - distance / (core * eye), 0.0, 1.0);
        // Players stand at eye height in Bedrock: measure from their feet.
        const double feet = actor->isPlayer() ? p.y - 1.62 : p.y;
        const double rise = std::clamp(1.0 - (feet - at.y) / ceiling, 0.0, 1.0);
        const double altitude = 1.0 - rise;
        const double gather = std::clamp((distance - core * orbitMin) / (core * orbitSpan), 0.0, 1.0);
        const double tangent = swirlSpeed * force * peak * edge * (1.0 + altitude * swirlLift);
        const double inward = inwardSpeed * force * (0.4 + 0.6 * falloff) * edge * gather * (1.0 - altitude * 0.85);
        const double thrown = throwSpeed * force * altitude * altitude * std::clamp(1.0 - distance / (core * throwReach), 0.0, 1.0);
        const double radial = inward - thrown;
        const double up = updraft * force * (falloff * falloff * 0.4 + nearCore * 0.6) * rise;
        const double tx = ix * radial - iz * tangent, tz = iz * radial + ix * tangent;
        double blend = std::min(blendMin + blendGain * falloff, blendMax) * weight;
        blend = 1.0 - std::pow(1.0 - blend, pullEvery);
        const auto& v = actor->getPosDelta();
        double nx = v.x + (tx - v.x) * blend, nz = v.z + (tz - v.z) * blend;
        double ny = v.y < up ? v.y + (up - v.y) * blend : v.y;
        if (actor->isOnGround() && falloff > 0.1) ny = std::max(ny, groundKick * (0.5 + falloff) * resist * lift);
        const double speed = std::sqrt(nx * nx + nz * nz);
        if (speed > maxSpin) nx *= maxSpin / speed, nz *= maxSpin / speed;
        push(*actor, Vec3(float(nx), float(std::min(ny, maxLift)), float(nz)));
        if (distance < range * fallRange) actor->setFallDistance(std::min(actor->getFallDistance(), safeFall));
    }
}

// StormImpact.hurt: damage inside the core, more toward the middle.
void hurt(BlockSource& region, storm::Type const& type, glm::dvec3 at, storm::Life const& life) {
    if (type.damage <= 0 || !life.grounded()) return;
    const double r = type.core() * hurtShare;
    const AABB box(Vec3(float(at.x - r), float(at.y - 2), float(at.z - r)), Vec3(float(at.x + r), float(at.y + type.height * 0.4), float(at.z + r)));
    for (auto* actor : region.getEntities(box, 0)) {
        if (!actor || !actor->isAlive() || isShip(*actor)) continue;
        if (!actor->hasCategory(ActorCategory::Mob)) continue;
        if (actor->isPlayer() && (actor->isCreative() || actor->isSpectator())) continue;
        const auto& p = actor->getPosition();
        const double distance = std::sqrt((p.x - at.x) * (p.x - at.x) + (p.z - at.z) * (p.z - at.z));
        if (distance >= r) continue;
        const float closeness = 1.0f - float(distance / r);
        actor->hurtByCause(type.damage * (0.4f + 1.2f * closeness), SharedTypes::Legacy::ActorDamageCause::FlyIntoWall);
    }
}

bool rippable(Block const& block, storm::Type const& type) {
    if (block.isAir()) return false;
    const auto& name = block.getTypeName();
    static const std::set<std::string> kept{"minecraft:water", "minecraft:flowing_water", "minecraft:lava", "minecraft:flowing_lava",
                                            "minecraft:stone", "minecraft:granite", "minecraft:diorite", "minecraft:andesite",
                                            "minecraft:tuff", "minecraft:deepslate", "minecraft:bedrock"};
    if (kept.contains(name) || name.find("door") != std::string::npos || name.find("tall_") != std::string::npos ||
        name.find("double_plant") != std::string::npos)
        return false;
    if (int(block.getBlockType().mBlockEntityType) != 0) return false;
    const float hardness = block.mDirectData->mDestroySpeed;
    return hardness >= 0 && hardness <= type.rip();
}

// StormRipper.strip: rips a few blocks off the ground around a funnel. Each column can only be
// dug `peel` deep. Bedrock has no flung falling blocks here: ripped blocks break without drops.
void strip(Level& level, BlockSource& region, storm::Type const& type, glm::dvec3 at, double r, int tries,
           std::unordered_map<std::int64_t, int>& carved) {
    for (int i = 0; i < tries; ++i) {
        const double angle = uniform() * glm::two_pi<double>();
        const double distance = std::sqrt(uniform()) * r;
        if (uniform() < distance / r * 0.6) continue;
        const int x = int(std::floor(at.x + std::cos(angle) * distance)), z = int(std::floor(at.z + std::sin(angle) * distance));
        if (!region.hasChunksAt(BlockPos(x, 0, z), 0, false)) continue;
        const int top = region.getAboveTopSolidBlock(x, z, false, false) - 1;
        const std::int64_t column = (std::int64_t(x) << 32) ^ std::uint32_t(z);
        auto [it, fresh] = carved.try_emplace(column, top - type.peel() + 1);
        const int floor = it->second;
        const int layers = 1 + int(uniform() * 2);
        for (int layer = 0; layer < layers; ++layer) {
            const BlockPos pos(x, top - layer, z);
            if (pos.y < floor || !rippable(region.getBlock(pos), type)) break;
            BlockChangeContext context{};
            level.destroyBlock(region, pos, false, context, BlockDestroySound::Silent);
        }
    }
}

// StormImpact.hurl: the throw when a funnel first touches down.
void hurl(BlockSource& region, storm::Type const& type, glm::dvec3 at) {
    const double range = type.core() * shockRange;
    const AABB box(Vec3(float(at.x - range), float(at.y - 2), float(at.z - range)),
                   Vec3(float(at.x + range), float(at.y + type.height * 0.2), float(at.z + range)));
    for (auto* actor : region.getEntities(box, 0)) {
        if (!actor || !movable(*actor)) continue;
        const auto& p = actor->getPosition();
        const double dx = p.x - at.x, dz = p.z - at.z;
        const double distance = std::sqrt(dx * dx + dz * dz);
        if (distance > range || distance < 1e-3) continue;
        const double falloff = 1.0 - distance / range;
        const double force = (0.4 + falloff) * type.pull;
        const auto& v = actor->getPosDelta();
        push(*actor, Vec3(float(v.x + (dx * force - dz * force * hurlSwirl) / distance), float(std::max(double(v.y), 0.4 + falloff * 0.6)),
                          float(v.z + (dz * force + dx * force * hurlSwirl) / distance)));
    }
}

// The texture of a block's sides, for the blocks flying around a funnel. Empty: not shown.
std::string textureOf(Block const& block) {
    const auto& name = block.getTypeName();
    if (block.isAir() || int(block.getBlockType().mBlockEntityType) != 0) return {};
    if (name.starts_with("cosmos:")) return "textures/blocks/cosmos/" + name.substr(7);
    static const std::map<std::string, std::string> plain{
        {"minecraft:grass_block", "dirt"},        {"minecraft:dirt", "dirt"},           {"minecraft:coarse_dirt", "coarse_dirt"},
        {"minecraft:grass_path", "dirt"},         {"minecraft:farmland", "dirt"},       {"minecraft:podzol", "dirt_podzol_side"},
        {"minecraft:mycelium", "mycelium_side"},  {"minecraft:sand", "sand"},           {"minecraft:red_sand", "red_sand"},
        {"minecraft:gravel", "gravel"},           {"minecraft:clay", "clay"},           {"minecraft:snow", "snow"},
        {"minecraft:snow_layer", "snow"},         {"minecraft:sandstone", "sandstone_normal"}, {"minecraft:stone", "stone"},
        {"minecraft:cobblestone", "cobblestone"}, {"minecraft:terracotta", "hardened_clay"},   {"minecraft:ice", "ice_packed"},
        {"minecraft:oak_log", "log_oak"},         {"minecraft:birch_log", "log_birch"}, {"minecraft:spruce_log", "log_spruce"},
        {"minecraft:oak_planks", "planks_oak"},   {"minecraft:mud", "mud"},             {"minecraft:moss_block", "moss_block"}};
    const auto it = plain.find(name);
    return it == plain.end() ? std::string() : "textures/blocks/" + it->second;
}

// StormVisual.refresh and follow.
void look(Storm& s, BlockSource& region, std::uint64_t time) {
    auto& l = s.look;
    if (s.ticks % paletteInterval == 1) {
        const bool seeded = !l.weights.empty();
        for (auto& [texture, weight] : l.weights) weight *= paletteDecay;
        std::erase_if(l.weights, [](auto const& entry) { return entry.second < paletteDrop; });
        for (int i = 0; i < funnels(s); ++i) {
            const auto at = funnelBase(s, i, time);
            for (int n = 0; n < (seeded ? samplesPerFunnel : samplesPerFunnel * seedBoost); ++n) {
                const double angle = uniform() * glm::two_pi<double>(), distance = std::sqrt(uniform()) * part(s, i).core() * sampleSpread;
                const int x = int(std::floor(at.x + std::cos(angle) * distance)), z = int(std::floor(at.z + std::sin(angle) * distance));
                if (!region.hasChunksAt(BlockPos(x, 0, z), 0, false)) continue;
                const double pick = uniform();
                const int top = region.getAboveTopSolidBlock(x, z, false, false) - 1;
                for (int depth = int(pick * pick * pick * probeDepth); depth >= 0; --depth)
                    if (const auto texture = textureOf(region.getBlock(BlockPos(x, top - depth, z))); !texture.empty()) {
                        l.weights[texture] += 1;
                        break;
                    }
            }
            const int x = int(std::floor(at.x)), z = int(std::floor(at.z));
            if (!region.hasChunksAt(BlockPos(x, 0, z), 0, false)) continue;
            const BlockPos ground(x, region.getAboveTopSolidBlock(x, z, false, false) - 1, z);
            const auto& block = region.getBlock(ground);
            const auto color = block.getBlockType().getMapColor(region, ground, block);
            if (color.r + color.g + color.b <= 0) continue;
            l.groundTarget[i] = glm::mix(glm::vec3(color.r, color.g, color.b), dustColor, groundGrit) * groundDark;
            if (!l.seen[i]) l.seen[i] = true, l.ground[i] = l.groundTarget[i];
        }
    }
    for (int i = 0; i < funnels(s); ++i) l.ground[i] += (l.groundTarget[i] - l.ground[i]) * groundEase;
    // The funnel trails behind the way it moves, with a tilt of its own and a slow bow.
    const double tilt = storm::unit(s.id, 0, 11) * glm::two_pi<double>(), amount = tiltMin + storm::unit(s.id, 0, 12) * (tiltMax - tiltMin);
    const double phase = s.ticks * bowRate + s.id * 1.7;
    const auto target = -s.heading * double(trailLean) + glm::dvec2(std::cos(tilt), std::sin(tilt)) * amount + glm::dvec2(std::cos(phase), std::sin(phase)) * double(bowLean);
    l.lean = l.lean ? *l.lean + (target - *l.lean) * double(leanEase) : target;
}

void lightning(Level& level, BlockSource& region, std::string const& dimension, std::uint64_t time, glm::dvec3 at, storm::Type const& type) {
    const double angle = uniform() * glm::two_pi<double>();
    const double distance = type.radius() * (0.3 + uniform() * 1.1);
    const int x = int(std::floor(at.x + std::cos(angle) * distance)), z = int(std::floor(at.z + std::sin(angle) * distance));
    if (!region.hasChunksAt(BlockPos(x, 0, z), 0, false)) return;
    const Vec3 ground(float(x) + 0.5f, float(region.getAboveTopSolidBlock(x, z, true, true)), float(z) + 0.5f);
    auto bolt = level.getActorFactory().createSpawnedActor(ActorDefinitionIdentifier("minecraft:lightning_bolt"), nullptr, ground, Vec2(0, 0));
    level.addGlobalEntity(region, std::move(bolt));
    bolts.push_back({dimension, glm::dvec3(ground.x, ground.y, ground.z), time});
}

bool spawn(Level& level, BlockSource& region, std::string const& dimension, glm::dvec3 anchor, Kind kind, StormWeather const& weather,
           std::uint64_t time) {
    const auto& type = storm::type(kind);
    Storm s;
    s.id = nextId++;
    s.dimension = dimension;
    s.kind = kind;
    s.variant = kind == Kind::Thunder ? storm::rollVariant(float(uniform())) : 0;
    s.start = std::int64_t(time);
    s.end = s.start + storm::appearTicks + type.life + storm::leaveTicks;
    s.tint = glm::vec3(weather.color);
    s.ground.fill(nan);
    s.groundTarget.fill(nan);
    // Thunder comes down right on the anchor; the rest start further off and drift toward it.
    if (kind == Kind::Thunder) {
        const double y = surface(region, anchor.x, anchor.z);
        s.position = {anchor.x, std::isnan(y) ? anchor.y : y, anchor.z};
        const double a = uniform() * glm::two_pi<double>();
        s.heading = {std::cos(a), std::sin(a)};
    } else {
        bool placed = false;
        for (int attempt = 0; attempt < 6 && !placed; ++attempt) {
            const double azimuth = uniform() * glm::two_pi<double>();
            const double distance = stormRange * (nearFraction + (farFraction - nearFraction) * uniform());
            const double x = anchor.x + std::cos(azimuth) * distance, z = anchor.z + std::sin(azimuth) * distance;
            const double y = surface(region, x, z);
            if (std::isnan(y)) continue;
            s.position = {x, y, z};
            const double drift = (uniform() - 0.5) * 0.9;
            const glm::dvec2 toward = glm::normalize(glm::dvec2(anchor.x - x, anchor.z - z));
            s.heading = {toward.x * std::cos(drift) - toward.y * std::sin(drift), toward.x * std::sin(drift) + toward.y * std::cos(drift)};
            placed = true;
        }
        if (!placed) return false;
    }
    static const char* names[] = {"twister", "tornado", "thunder storm"};
    ll::mod::NativeMod::current()->getLogger().info("A {} forms in {} at {:.0f} {:.0f}", names[int(kind)], dimension, s.position.x, s.position.z);
    storms.push_back(std::move(s));
    (void)level;
    return true;
}

// CosmosStormManager.pick: thunder, then tornado, then twister; what is left is no storm.
std::optional<Kind> pick(StormWeather const& weather, double roll) {
    if (roll < weather.thunder) return Kind::Thunder;
    roll -= weather.thunder;
    if (roll < weather.tornado) return Kind::Tornado;
    roll -= weather.tornado;
    if (roll < weather.twister) return Kind::Twister;
    return std::nullopt;
}

// StormEntity.tick on the server. False once the storm is over.
bool tickStorm(Level& level, Storm& s, std::uint64_t time, std::vector<Player*> const& players) {
    ++s.ticks;
    Player* nearest = nullptr;
    double best = despawnRange * despawnRange;
    for (auto* player : players) {
        const auto& p = player->getPosition();
        const double d = nearestFunnelSquared(s, time, p.x, p.z);
        if (d < best) best = d, nearest = player;
    }
    if (s.ticks % 20 == 1) s.guide = nearest ? std::optional(glm::dvec3(nearest->getPosition().x, 0, nearest->getPosition().z)) : std::nullopt;
    if (std::int64_t(time) >= s.end || (s.ticks % 100 == 0 && !s.guide) || !nearest) return false;
    auto& region = nearest->getDimensionBlockSource();
    if (s.carved.size() > carveLimit) s.carved.clear();
    const int total = funnels(s);

    // StormEntity.settle: the ground under the centre and each funnel, eased.
    const bool resample = s.ticks % sampleInterval == 0 || std::isnan(s.anchorTarget);
    if (resample) s.anchorTarget = sample(region, s.position.x, s.position.z, storm::type(s.kind).foot());
    s.anchor = ease(s.anchor, s.anchorTarget);
    for (int i = 0; i < total; ++i) {
        if (resample) {
            const auto offset = storm::layout(total, i, double(time) - double(s.start), s.id);
            s.groundTarget[i] = sample(region, s.position.x + offset.x, s.position.z + offset.y, part(s, i).foot());
        }
        s.ground[i] = ease(s.ground[i], s.groundTarget[i]);
    }

    // StormEntity.steer: wander, pulled back toward the player when far off.
    storm::Life lead = lifeOf(s, 0, time);
    for (int i = 1; i < total; ++i)
        if (const auto life = lifeOf(s, i, time); life.reach > lead.reach) lead = life;
    if (s.ticks % 60 == 0) s.aim = float((uniform() - 0.5) * 2 * turnLimit);
    s.turn += (s.aim - s.turn) * turnEase;
    s.heading = {s.heading.x * std::cos(s.turn) - s.heading.y * std::sin(s.turn), s.heading.x * std::sin(s.turn) + s.heading.y * std::cos(s.turn)};
    if (s.guide) {
        const glm::dvec2 to(s.guide->x - s.position.x, s.guide->z - s.position.z);
        const double distance = glm::length(to);
        if (distance > stormRange * leash) s.heading += to / distance * guidePull;
    }
    s.heading = glm::dot(s.heading, s.heading) < 1e-6 ? glm::dvec2(1, 0) : glm::normalize(s.heading);
    const double descent = 0.25 + 0.75 * lead.reach * lead.reach * lead.reach;
    const double pace = storm::type(s.kind).speed * descent * (0.35 + 0.65 * lead.thin);
    const double nx = s.position.x + s.heading.x * pace, nz = s.position.z + s.heading.y * pace;
    if (!region.hasChunksAt(BlockPos(int(std::floor(nx)), 0, int(std::floor(nz))), 0, false)) {
        const double c = std::cos(blockedTurn), sn = std::sin(blockedTurn);
        s.heading = glm::normalize(glm::dvec2(s.heading.x * c - s.heading.y * sn, s.heading.x * sn + s.heading.y * c));
    } else {
        s.position = {nx, std::isnan(s.anchor) ? s.position.y : s.anchor, nz};
    }

    // StormEntity.serverTick: what each funnel does.
    for (int i = 0; i < total; ++i) {
        const auto& type = part(s, i);
        const auto life = lifeOf(s, i, time);
        const auto base = funnelBase(s, i, time);
        if ((time + i) % pullEvery == 0) pull(region, type, base, life);
        if ((time + i) % 10 == 0) hurt(region, type, base, life);
        if ((time + i) % 4 == 0 && life.grounded() && type.scour > 0)
            strip(level, region, type, base, type.core(), int(std::lround(type.scour * life.thin * life.fade)), s.carved);
        if (!s.touched[i] && life.grounded()) {
            s.touched[i] = true;
            level.playSound(SharedTypes::Legacy::LevelSoundEvent::Thunder, Vec3(float(base.x), float(base.y), float(base.z)), 8.0f, 0.55f);
            strip(level, region, type, base, type.core() * crater, type.scour * craterPasses, s.carved);
            hurl(region, type, base);
        }
    }
    // StormImpact.bolt: lightning around grounded funnels.
    const auto& stormType = storm::type(s.kind);
    if (stormType.bolts > 0 && int(uniform() * stormType.bolts) == 0) {
        const int i = int(uniform() * total) % total;
        if (lifeOf(s, i, time).grounded()) {
            const auto base = funnelBase(s, i, time);
            lightning(level, region, s.dimension, time, base, stormType);
            if (uniform() < doubleStrike) lightning(level, region, s.dimension, time, base, stormType);
        }
    }
    look(s, region, time);
    return true;
}

void publish(std::uint64_t time) {
    std::map<std::string, StormDraw> next;
    std::erase_if(bolts, [&](Bolt const& bolt) { return time > bolt.tick + std::uint64_t(strikeTicks) || time < bolt.tick; });
    for (auto& s : storms) {
        std::vector<std::pair<std::string, float>> palette(s.look.weights.begin(), s.look.weights.end());
        std::sort(palette.begin(), palette.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
        if (palette.size() > std::size_t(paletteSize)) palette.resize(std::size_t(paletteSize));
        for (int i = 0; i < funnels(s); ++i) {
            storm::FunnelDraw draw;
            draw.base = funnelBase(s, i, time);
            draw.previous = s.look.last[i].value_or(draw.base);
            s.look.last[i] = draw.base;
            draw.age = double(time) - double(s.start);
            draw.phase = float(std::fmod(s.id * 1.37 + i * 3.1, 97.0));
            draw.lean = s.look.lean.value_or(glm::dvec2(0));
            draw.ground = s.look.ground[i];
            draw.palette = palette;
            for (const auto& bolt : bolts) {
                const double distance = glm::distance(bolt.at, draw.base);
                if (bolt.dimension != s.dimension || distance > strikeRange) continue;
                draw.strike = std::max(draw.strike, float((1 - double(time - bolt.tick) / strikeTicks) * (1 - distance / strikeRange)));
            }
            draw.kind = storm::funnelKind(s.kind, s.variant, i);
            draw.life = lifeOf(s, i, time);
            draw.tint = s.tint;
            draw.flash = storm::type(s.kind).flash;
            draw.seed = s.id * 8 + i;
            next[s.dimension].tick = time;
            next[s.dimension].funnels.push_back(std::move(draw));
        }
    }
    std::scoped_lock lock(feedMutex);
    feed = std::move(next);
}
}

// Storms are kept under the universe data's dimension names (minecraft:overworld for Earth).
std::string keyOf(Player& player) { return dimensionKey(int(player.getDimensionId()), *player.getDimension().mName); }

void updateStorms(Level& level, std::uint64_t tick) {
    std::map<std::string, std::vector<Player*>> players;
    level.forEachPlayer([&](Player& player) {
        players[keyOf(player)].push_back(&player);
        return true;
    });
    // CosmosStormManager.roll, per dimension with storms and players.
    for (auto& [dimension, here] : players) {
        const auto* weather = weatherOf(dimension);
        if (!weather || weather->timer <= 0) continue;
        const auto due = nextRoll.find(dimension);
        if (due != nextRoll.end() && tick < due->second) continue;
        const bool first = due == nextRoll.end();
        nextRoll[dimension] = tick + std::uint64_t(weather->timer);
        if (first) continue; // The first visit only starts the clock.
        if (std::count_if(storms.begin(), storms.end(), [&](Storm const& s) { return s.dimension == dimension; }) >= maxActive) continue;
        const auto kind = pick(*weather, uniform());
        if (!kind) continue;
        auto* player = here[std::size_t(uniform() * here.size()) % here.size()];
        const auto& p = player->getPosition();
        spawn(level, player->getDimensionBlockSource(), dimension, glm::dvec3(p.x, p.y, p.z), *kind, *weather, tick);
    }
    for (auto it = storms.begin(); it != storms.end();) {
        const auto found = players.find(it->dimension);
        const bool alive = found != players.end() && tickStorm(level, *it, tick, found->second);
        if (!alive) {
            ll::mod::NativeMod::current()->getLogger().info("A storm in {} is over", it->dimension);
            it = storms.erase(it);
        } else {
            ++it;
        }
    }
    publish(tick);
}

bool startStorm(Player& player, Kind kind) {
    const auto dimension = keyOf(player);
    const auto* weather = weatherOf(dimension);
    if (!weather) return false;
    const auto& p = player.getPosition();
    return spawn(player.getLevel(), player.getDimensionBlockSource(), dimension, glm::dvec3(p.x, p.y, p.z), kind, *weather,
                 player.getLevel().getCurrentTick().tickID);
}

int stopStorms(Player& player) {
    const auto dimension = keyOf(player);
    const auto before = storms.size();
    std::erase_if(storms, [&](Storm const& s) { return s.dimension == dimension; });
    return int(before - storms.size());
}

void clearStorms() {
    storms.clear();
    nextRoll.clear();
    bolts.clear();
    std::scoped_lock lock(feedMutex);
    feed.clear();
}

StormDraw stormFunnels(std::string const& dimension) {
    std::scoped_lock lock(feedMutex);
    const auto it = feed.find(dimension);
    return it == feed.end() ? StormDraw{} : it->second;
}
}
