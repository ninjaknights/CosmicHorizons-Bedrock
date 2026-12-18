#include "integration/minecraft/Gameplay.h"
#include "integration/minecraft/Ship.h"
#include "universe/Universe.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/player/PlayerUseItemEvent.h"
#include "ll/api/event/world/BlockChangedEvent.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/Mob.h"
#include "mc/world/actor/player/AbilitiesIndex.h"
#include "mc/world/actor/player/Player.h"
#include "mc/deps/nbt/CompoundTag.h"
#include "mc/world/Container.h"
#include "mc/world/actor/player/Inventory.h"
#include "mc/world/effect/EffectDuration.h"
#include "mc/world/effect/MobEffectIds.h"
#include "mc/world/effect/MobEffectInstance.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/item/components/FoodItemComponent.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/block/BlockChangeContext.h"
#include "mc/world/level/Spawner.h"
#include "mc/world/phys/AABB.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/FallingBlock.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/phys/HitResult.h"
#include "mc/deps/shared_types/legacy/actor/ActorDamageCause.h"
#include "mc/deps/shared_types/legacy/actor/ArmorSlot.h"
#include <glm/mat3x3.hpp>
#include <glm/matrix.hpp>
#include <glm/vec3.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <cmath>
#include <vector>

#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>
#include <map>
#include <set>
#include <mutex>
#include <random>
#include <string_view>
#include <string>

namespace cosmos {
namespace {
constexpr unsigned slowFalling = 27;

double gravityOf(Actor const& actor) {
    // One small map per thread (client and server both tick mobs), filled on first sight.
    thread_local std::map<std::string, double> known;
    const auto& name = *actor.getDimension().mName;
    if (const auto it = known.find(name); it != known.end()) return it->second;
    return known[name] = dimensionGravity(name);
}

// LivingEntityGravityMixin: after a mob moves, Cosmic Horizons gives back the part of the
// overworld's 0.08 blocks/tick^2 that the body does not have, and shortens the fall distance by
// the same share of each tick's fall, so landings hurt as much as the lower speed warrants.
// Flying, swimming, gliding and slow falling are left alone. Runs on client and server alike,
// so the player's own prediction agrees with the server.
LL_TYPE_INSTANCE_HOOK(MobGravity, ll::memory::HookPriority::Normal, Mob, &Mob::$normalTick, void) {
    origin();
    const double gravity = gravityOf(*this);
    if (gravity >= 1) return;
    // A ship has its own gravity, and whoever rides something doesn't fall.
    if (isShip(*this) || getVehicle()) return;
    if (isPlayer() && static_cast<Player const*>(static_cast<Actor const*>(this))->isFlying()) return;
    if (isInWater() || isGliding() || getEffect(slowFalling)) return;
    auto& velocity = const_cast<Vec3&>(getPosDelta());
    const double falling = -std::min(0.0, double(velocity.y));
    velocity.y += float(0.08 * (1 - gravity));
    if (!isOnGround() && falling > 0) {
        const float fall = getFallDistance();
        if (fall > 0) setFallDistance(std::max(0.0f, fall - float(falling * (1 - gravity))));
    }
}
// ---- Marshmallows (MarshmallowOnAStickItem) -----------------------------------------------------
// Cosmic Horizons keeps one stick with a "Roastedness" count; here each stage is its own item and
// the count lives here while the stick is held. Holding a stick toward a lit campfire heats it
// for 20 ticks, then roasts it one step at a time (0.67 chance a tick). Past charred it keeps
// burning on its own and at 200 it is gone.
constexpr std::string_view stickPrefix = "cosmos:marshmallow_on_a_stick_";
constexpr int heatUntilRoast = 20, charredMax = 180, maxRoast = 200;
struct Stage {
    std::string_view name;
    int from, to; // Roastedness range.
};
constexpr Stage stages[] = {{"raw", 0, 0},          {"toasted", 1, 40},    {"gooey", 41, 95},    {"golden", 96, 99},
                            {"perfect", 100, 100},  {"charred", 101, 180}, {"flaming", 181, maxRoast}};

Stage const* stageNamed(std::string_view item) {
    if (!item.starts_with(stickPrefix)) return nullptr;
    item.remove_prefix(stickPrefix.size());
    for (const auto& stage : stages)
        if (stage.name == item) return &stage;
    return nullptr;
}
Stage const& stageAt(int roastedness) {
    for (const auto& stage : stages)
        if (roastedness <= stage.to) return stage;
    return stages[std::size(stages) - 1];
}

struct Roast {
    std::string item;
    int heat = 0, roastedness = 0;
};
std::map<std::int64_t, Roast> roasts;
std::mt19937 random{std::random_device{}()};

bool litCampfire(Block const& block) {
    const auto& name = block.getTypeName();
    if (name != "minecraft:campfire" && name != "minecraft:soul_campfire") return false;
    const auto& tag = *block.mSerializationId;
    if (!tag.contains("states")) return true;
    const auto& states = tag.at("states").get<CompoundTag>();
    return !states.contains("extinguished") || states.at("extinguished").get<int>() == 0;
}

bool lookingAtCampfire(Player& player) {
    const auto hit = player.traceRay(5.5f, false, true);
    return hit.mType == HitResultType::Tile && litCampfire(player.getDimensionBlockSource().getBlock(hit.mBlock));
}

ItemStack named(std::string_view name) {
    ItemStack stack;
    if (!name.empty()) stack.reinit(name, 1, 0);
    return stack;
}

void give(Actor& actor, MobEffectIds id, int ticks, int amplifier = 0) {
    MobEffectInstance effect(uint(id), EffectDuration{ticks});
    effect.mAmplifier = amplifier;
    actor.addEffect(effect);
}

// finishUsingItem: what each stage does when eaten (the stick itself comes back through the
// item's using_converts_to). Luck has no Bedrock counterpart.
LL_TYPE_INSTANCE_HOOK(EatMarshmallow, ll::memory::HookPriority::Normal, FoodItemComponent, &FoodItemComponent::$eatItem, Item const*,
                      ItemStack& instance, Actor& actor, Level& level) {
    const auto* stage = stageNamed(instance.getTypeName());
    const auto result = origin(instance, actor, level);
    if (!stage) return result;
    const std::string_view name = stage->name;
    if (name == "toasted") give(actor, MobEffectIds::Saturation, 60);
    else if (name == "gooey") give(actor, MobEffectIds::Saturation, 120);
    else if (name == "golden") give(actor, MobEffectIds::Saturation, 300), give(actor, MobEffectIds::Regeneration, 200);
    else if (name == "perfect") give(actor, MobEffectIds::Saturation, 400), give(actor, MobEffectIds::Regeneration, 200, 1);
    else if (name == "charred" || name == "flaming") {
        give(actor, MobEffectIds::Hunger, 80, 1);
        give(actor, MobEffectIds::Poison, 40);
        if (name == "flaming") actor.setOnFire(4, true);
    }
    return result;
}

// The roasting stick takes a marshmallow from the inventory and becomes a raw marshmallow on a stick.
ll::event::ListenerPtr stickListener;
void onUse(ll::event::PlayerUseItemEvent& event) {
    auto& player = event.self();
    if (event.item().getTypeName() != "cosmos:roasting_stick") return;
    auto& inventory = player.getInventory();
    for (int slot = 0; slot < inventory.getContainerSize(); ++slot) {
        if (inventory.getItem(slot).getTypeName() != "cosmos:marshmallow") continue;
        inventory.removeItem(slot, 1);
        player.setSelectedItem(named("cosmos:marshmallow_on_a_stick_raw"));
        player.sendInventory(false);
        event.cancel();
        return;
    }
}

// ---- Falling dust (CosmosGravityBlock) ------------------------------------------------------------
// Lunar and martian dust fall like sand. Bedrock packs cannot make a block fall, so the mod
// watches block changes and starts the fall with the game's own falling-block code (the sand
// block's), which turns the block into a falling block entity.
std::set<std::string> fallingBlocks;
ll::event::ListenerPtr blockListener;
FallingBlock const* sandBlock() {
    static FallingBlock const* sand = [] {
        const auto block = Block::tryGetFromRegistry(HashedString("minecraft:sand"));
        // Sand is a FallingBlock (SandBlock derives from it).
        return block ? static_cast<FallingBlock const*>(&block->getBlockType()) : nullptr;
    }();
    return sand;
}
void fallIfFree(BlockSource& region, BlockPos const& pos, int depth) {
    const auto& block = region.getBlock(pos);
    if (!fallingBlocks.contains(block.getTypeName())) return;
    const auto* sand = sandBlock();
    if (!sand || pos.y <= region.getMinHeight() || !sand->$isFreeToFall(region, BlockPos(pos.x, pos.y - 1, pos.z))) return;
    if (depth > 512) return;
    sand->$startFalling(region, pos, block, false);
}
void onBlockChanged(ll::event::BlockChangedEvent& event) {
    if (event.layer() != 0 || fallingBlocks.empty()) return;
    auto& region = event.blockSource();
    if (region.getILevel().isClientSide()) return;
    const auto pos = event.pos();
    static thread_local int depth = 0; // Columns fall one block after another.
    ++depth;
    fallIfFree(region, pos, depth);
    fallIfFree(region, BlockPos(pos.x, pos.y + 1, pos.z), depth);
    --depth;
}

// ---- Anoxia and Scorched (AnoxiaEffect, ScorchedEffect) -----------------------------------------
// In space and on every Cosmic Horizons body, survival players without the full space suit lose
// a heart a second; inside a star they lose two. Bedrock has no custom effects, so the damage is
// dealt here and a message says why.
bool fullSuit(Player const& player) {
    using SharedTypes::Legacy::ArmorSlot;
    constexpr std::pair<ArmorSlot, std::string_view> pieces[] = {{ArmorSlot::Head, "cosmos:space_suit_helmet"},
                                                                 {ArmorSlot::Torso, "cosmos:space_suit_chestplate"},
                                                                 {ArmorSlot::Legs, "cosmos:space_suit_leggings"},
                                                                 {ArmorSlot::Feet, "cosmos:space_suit_boots"}};
    for (const auto& [slot, name] : pieces)
        if (player.getArmor(slot).getTypeName() != name) return false;
    return true;
}

bool insideStar(Player const& player, std::string const& dimension, std::uint64_t tick) {
    const auto* system = universe().byDimension(dimension);
    if (!system) return false;
    const auto& at = player.getPosition();
    const glm::dvec3 position(at.x, at.y, at.z);
    for (std::size_t i = 0; i < system->bodies.size(); ++i) {
        const auto& body = system->bodies[i];
        if (body.kind != BodyKind::Star) continue;
        const double half = body.edge / 2;
        const auto center = bodyCenter(*system, i, double(tick));
        if (glm::dot(position - center, position - center) > 3.15 * half * half) continue;
        const auto local = glm::transpose(bodyRotation(*system, i, double(tick))) * (position - center) / half;
        if (std::abs(local.x) <= 1 && std::abs(local.y) <= 1 && std::abs(local.z) <= 1) return true;
    }
    return false;
}

std::set<std::int64_t> choking, burning;

// SpaceSuitFlight stand-in: in zero gravity a full suit lets its wearer fly (jump to rise, sneak
// to sink), as Bedrock's own flight does. Cosmic Horizons' thruster physics and body roll are not
// ported.
std::set<std::int64_t> suitFliers;
void updateSuitFlight(Player& player, bool canFly, std::set<std::int64_t>& now) {
    const auto id = player.getOrCreateUniqueID().rawID;
    if (canFly) {
        now.insert(id);
        if (!suitFliers.contains(id)) {
            player.setAbility(AbilitiesIndex::MayFly, true);
            player.sendMessage("\u00a7bSpace suit thrusters on: double-tap jump to fly.");
        }
    } else if (suitFliers.contains(id) && !player.isCreative() && !player.isSpectator()) {
        player.setAbility(AbilitiesIndex::Flying, false);
        player.setAbility(AbilitiesIndex::MayFly, false);
    }
}

// ---- Thrown things ----------------------------------------------------------------------------------
// Steel balls are projectiles in the pack (they bounce off blocks); once one has stopped for half a
// second it becomes its item again, so it can be picked up as in Cosmic Horizons.
// Black hole grenades (BlackholeGrenadeBehavior, GrenadeSettings): after resting 40 ticks (or 120
// ticks after the throw) the grenade rises 1.5 blocks, bobs for 30 ticks, collapses for 82, then a
// black hole grows for 140 ticks to 16.5 x 0.375 blocks, holds for 50 and shrinks for 30. It pulls
// creatures within 10 blocks and swallows up to 10 blocks a tick (20 while holding) inside its
// radius. The lensing sphere it is drawn with in Java is not ported; portal particles stand in.
struct Thrown {
    glm::dvec3 last{};
    int still = 0, age = 0;
    int phase = 0, phaseTicks = 0; // 0 flying, 1 rising, 2 bobbing, 3 collapsing, 4 black hole.
    glm::dvec3 rest{};
};
std::map<std::int64_t, Thrown> thrown;
std::mt19937 holeRandom{std::random_device{}()};

constexpr int floatDelay = 40, floatAge = 120, bobTicks = 30, collapseTicks = 12 + 30 + 40;
constexpr int growTicks = 140, holdTicks = 50, shrinkTicks = 30;
constexpr double maxScale = 16.5, radiusPerScale = 0.375, suckRadius = 10, riseHeight = 1.5;

double holeRadius(int ticks) {
    double scale;
    if (ticks < growTicks) scale = maxScale * ticks / growTicks;
    else if (ticks < growTicks + holdTicks) scale = maxScale;
    else scale = maxScale * std::max(0.0, 1 - double(ticks - growTicks - holdTicks) / shrinkTicks);
    return scale * radiusPerScale;
}

bool swallowable(Block const& block) {
    static const std::set<std::string> kept{"minecraft:air", "minecraft:bedrock", "minecraft:barrier", "minecraft:command_block",
                                            "minecraft:chain_command_block", "minecraft:repeating_command_block", "minecraft:structure_block",
                                            "minecraft:jigsaw", "minecraft:end_portal_frame", "minecraft:end_portal", "minecraft:end_gateway",
                                            "minecraft:reinforced_deepslate", "minecraft:allow", "minecraft:deny", "minecraft:border_block",
                                            "minecraft:water", "minecraft:flowing_water", "minecraft:lava", "minecraft:flowing_lava"};
    return !block.isAir() && !kept.contains(block.getTypeName()) && !block.getTypeName().starts_with("minecraft:light_block");
}

void setAir(BlockSource& region, BlockPos const& pos) {
    static Block const* air = [] {
        const auto block = Block::tryGetFromRegistry(HashedString("minecraft:air"));
        return block ? &*block : nullptr;
    }();
    if (!air) return;
    BlockChangeContext context{};
    region.setBlock(pos, *air, 3, nullptr, context);
}

void tickHole(Actor& grenade, Thrown& state, Level& level) {
    auto& region = grenade.getDimensionBlockSource();
    const auto& at = grenade.getPosition();
    const glm::dvec3 center(at.x, at.y, at.z);
    const int t = state.phaseTicks;
    if (state.phase == 4) {
        const double radius = holeRadius(t);
        // Pull: creatures within reach drift toward the center, faster when closer.
        const AABB box(Vec3(float(center.x - suckRadius), float(center.y - suckRadius), float(center.z - suckRadius)),
                       Vec3(float(center.x + suckRadius), float(center.y + suckRadius), float(center.z + suckRadius)));
        for (auto* actor : region.getEntities(box, 0)) {
            if (!actor || actor == &grenade || actor->getTypeName().starts_with("cosmos:")) continue;
            const auto& p = actor->getPosition();
            const glm::dvec3 offset = center - glm::dvec3(p.x, p.y, p.z);
            const double distance = glm::length(offset);
            if (distance > suckRadius || distance < 1e-3) continue;
            if (actor->isPlayer() && (actor->isCreative() || actor->isSpectator())) continue;
            const auto pull = offset / distance * (0.02 + 0.08 * (1 - distance / suckRadius));
            auto& velocity = const_cast<Vec3&>(actor->getPosDelta());
            velocity.x += float(pull.x), velocity.y += float(pull.y), velocity.z += float(pull.z);
            if (distance < radius * 0.25 + 0.6 && t % 10 == 0) actor->hurtByCause(4, SharedTypes::Legacy::ActorDamageCause::Void);
        }
        // Swallow blocks: random cells inside the radius, nearest-first on average.
        const int budget = (t >= growTicks && t < growTicks + holdTicks) ? 20 : 10;
        std::uniform_real_distribution<double> unit(-1, 1);
        int eaten = 0;
        for (int tries = 0; tries < 600 && eaten < budget && radius >= 0.5; ++tries) {
            glm::dvec3 d(unit(holeRandom), unit(holeRandom), unit(holeRandom));
            if (glm::dot(d, d) > 1) continue;
            const auto cell = center + d * radius;
            const BlockPos pos(int(std::floor(cell.x)), int(std::floor(cell.y)), int(std::floor(cell.z)));
            if (!swallowable(region.getBlock(pos))) continue;
            setAir(region, pos);
            ++eaten;
        }
        if (t % 2 == 0) level.spawnParticleEffect("minecraft:portal_reverse_particle", at, &grenade.getDimension());
    } else if (state.phase == 3 && t % 3 == 0) {
        level.spawnParticleEffect("minecraft:portal_reverse_particle", at, &grenade.getDimension());
    }
}

bool hooked{}, eatHooked{};
}

void updateThrown(Level& level, std::uint64_t) {
    std::set<std::int64_t> seen;
    std::vector<Actor*> finished;
    for (auto* actor : level.getRuntimeActorList()) {
        if (!actor) continue;
        const auto& type = actor->getTypeName();
        const bool ball = type.starts_with("cosmos:steel_ball_"), grenade = type == "cosmos:blackhole_grenade";
        if (!ball && !grenade) continue;
        const auto id = actor->getOrCreateUniqueID().rawID;
        seen.insert(id);
        auto& state = thrown[id];
        const auto& p = actor->getPosition();
        const glm::dvec3 now(p.x, p.y, p.z);
        state.still = glm::distance(now, state.last) < 0.01 ? state.still + 1 : 0;
        state.last = now;
        ++state.age;
        if (ball) {
            if (state.still >= 10) {
                level.getSpawner().spawnItem(actor->getDimensionBlockSource(), named(type), nullptr, p, 0);
                finished.push_back(actor);
            }
            continue;
        }
        ++state.phaseTicks;
        switch (state.phase) {
        case 0:
            if (state.still >= floatDelay || state.age >= floatAge) state.phase = 1, state.phaseTicks = 0, state.rest = now;
            break;
        case 1: { // Rise at FLOAT_SPEED to 1.5 blocks above where it stopped.
            const double y = std::min(state.rest.y + riseHeight, state.rest.y + 0.02 * state.phaseTicks * 2);
            actor->teleport(Vec3(float(state.rest.x), float(y), float(state.rest.z)), actor->getDimensionId());
            if (y >= state.rest.y + riseHeight) state.phase = 2, state.phaseTicks = 0;
            break;
        }
        case 2: {
            const double y = state.rest.y + riseHeight + std::sin(state.phaseTicks * glm::pi<double>() / bobTicks) * 0.25;
            actor->teleport(Vec3(float(state.rest.x), float(y), float(state.rest.z)), actor->getDimensionId());
            if (state.phaseTicks >= bobTicks) state.phase = 3, state.phaseTicks = 0;
            break;
        }
        case 3:
            if (state.phaseTicks >= collapseTicks) state.phase = 4, state.phaseTicks = 0;
            break;
        case 4:
            if (state.phaseTicks >= growTicks + holdTicks + shrinkTicks) finished.push_back(actor);
            break;
        }
        if (state.phase >= 3) tickHole(*actor, state, level);
    }
    for (auto* actor : finished) {
        thrown.erase(actor->getOrCreateUniqueID().rawID);
        actor->remove();
    }
    std::erase_if(thrown, [&](auto const& entry) { return !seen.contains(entry.first); });
}

void updateSurvival(Level& level, std::uint64_t tick) {
    std::set<std::int64_t> nowChoking, nowBurning, nowFlying;
    level.forEachPlayer([&](Player& player) {
        const auto& dimension = *player.getDimension().mName;
        if (!player.isCreative() && !player.isSpectator())
            updateSuitFlight(player, player.isAlive() && dimensionGravity(dimension) == 0 && fullSuit(player), nowFlying);
        if (player.isCreative() || player.isSpectator() || !player.isAlive()) return true;
        if (!dimension.starts_with("cosmos:")) return true;
        const auto id = player.getOrCreateUniqueID().rawID;
        if (insideStar(player, dimension, tick)) {
            nowBurning.insert(id);
            if (!burning.contains(id)) player.sendMessage("\u00a7cYou are inside a star.");
            if (tick % 20 == 0) player.hurtByCause(4, SharedTypes::Legacy::ActorDamageCause::Fire);
        }
        if (!fullSuit(player)) {
            nowChoking.insert(id);
            if (!choking.contains(id)) player.sendMessage("\u00a7cThere is no air here: wear a full space suit.");
            if (tick % 20 == 0) player.hurtByCause(2, SharedTypes::Legacy::ActorDamageCause::Suffocation);
        }
        return true;
    });
    choking = std::move(nowChoking);
    burning = std::move(nowBurning);
    suitFliers = std::move(nowFlying);
}

void updateItems(Level& level) {
    std::set<std::int64_t> seen;
    level.forEachPlayer([&](Player& player) {
        const auto id = player.getOrCreateUniqueID().rawID;
        const auto name = player.getSelectedItem().getTypeName();
        const auto* stage = stageNamed(name);
        if (!stage) return true;
        seen.insert(id);
        auto& roast = roasts[id];
        if (roast.item != name) roast = {name, 0, stage->from};
        if (lookingAtCampfire(player)) {
            if (roast.heat >= heatUntilRoast || roast.roastedness > charredMax) {
                if (roast.roastedness >= maxRoast) {
                    player.setSelectedItem(ItemStack());
                    player.sendInventory(false);
                    roasts.erase(id);
                    return true;
                }
                if (std::uniform_real_distribution<float>(0, 1)(random) <= 0.67f) ++roast.roastedness;
            } else {
                ++roast.heat;
            }
        } else {
            if (roast.roastedness > charredMax) {
                if (roast.roastedness >= maxRoast) {
                    player.setSelectedItem(ItemStack());
                    player.sendInventory(false);
                    roasts.erase(id);
                    return true;
                }
                ++roast.roastedness;
            }
            if (roast.heat > 0) --roast.heat;
        }
        const auto& now = stageAt(roast.roastedness);
        if (now.name != stage->name) {
            roast.item = std::string(stickPrefix) + std::string(now.name);
            player.setSelectedItem(named(roast.item));
            player.sendInventory(false);
        }
        return true;
    });
    std::erase_if(roasts, [&](auto const& entry) { return !seen.contains(entry.first); });
}

double dimensionGravity(std::string const& dimension) {
    if (dimension == "minecraft:overworld" || dimension.empty()) return 1;
    for (const auto& system : universe().systems) {
        if (system.dimension == dimension) return std::clamp(system.gravity, 0.0, 1.0);
        for (const auto& body : system.bodies)
            if (body.landing && body.landing->dimension == dimension) return std::clamp(body.landing->gravity, 0.0, 1.0);
    }
    return 1;
}

bool installGameplay() {
    auto& logger = ll::mod::NativeMod::current()->getLogger();
    if (!hooked) hooked = MobGravity::hook() == 0;
    if (!hooked) logger.warn("Low gravity unavailable: could not hook mob ticks");
    if (!eatHooked) eatHooked = EatMarshmallow::hook() == 0;
    if (!eatHooked) logger.warn("Marshmallow effects unavailable: could not hook eating");
    if (fallingBlocks.empty()) {
        std::ifstream in(ll::mod::NativeMod::current()->getModDir() / "cosmos" / "falling_blocks.json");
        const auto list = nlohmann::json::parse(in, nullptr, false);
        if (list.is_array())
            for (const auto& name : list)
                if (name.is_string()) fallingBlocks.insert(name.get<std::string>());
        if (fallingBlocks.empty()) logger.warn("No falling blocks listed in cosmos/falling_blocks.json");
    }
    if (!blockListener) blockListener = ll::event::EventBus::getInstance().emplaceListener<ll::event::BlockChangedEvent>(onBlockChanged);
    if (!stickListener) stickListener = ll::event::EventBus::getInstance().emplaceListener<ll::event::PlayerUseItemEvent>(onUse);
    return hooked;
}

void removeGameplay() {
    if (hooked) MobGravity::unhook();
    if (eatHooked) EatMarshmallow::unhook();
    if (stickListener) ll::event::EventBus::getInstance().removeListener(stickListener);
    stickListener.reset();
    if (blockListener) ll::event::EventBus::getInstance().removeListener(blockListener);
    blockListener.reset();
    hooked = eatHooked = false;
    roasts.clear();
    thrown.clear();
    choking.clear();
    burning.clear();
    suitFliers.clear();
}
}
