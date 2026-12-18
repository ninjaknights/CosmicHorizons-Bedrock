#include "integration/minecraft/Flags.h"
#include "integration/minecraft/PlanetDimension.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/player/PlayerInteractBlockEvent.h"
#include "ll/api/event/world/BlockChangedEvent.h"
#include "ll/api/mod/NativeMod.h"
#include "mc/deps/core/math/Vec2.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/nbt/CompoundTag.h"
#include "mc/util/VariantParameterList.h"
#include "mc/world/actor/Actor.h"
#include "mc/util/NamedMolangScript.h"
#include "mc/world/actor/ActorDefinitionDescriptor.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/actor/Mob.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/common/FacingID.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/Spawner.h"
#include "mc/world/level/block/Block.h"
#include "mc/world/level/block/BlockChangeContext.h"
#include "mc/world/level/block/BlockType.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/phys/AABB.h"

#include <glm/geometric.hpp>
#include <glm/vec3.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace cosmos {
namespace {
constexpr const char *flagName = "cosmos:flag", *topName = "cosmos:flag_top", *clothName = "cosmos:flag_cloth", *bannerName = "minecraft:banner";
// Facings as Minecraft numbers them (down, up, north, south, west, east); 6 is the inventory pose a
// flag has between being placed and being turned here.
constexpr int itemPose = 6;
constexpr int steps[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
// FlagFrame.HINGE_DEPTH: where the cloth hangs from, in pixels up the two-block pole.
constexpr double hingeDepth = 32 - 8.0 / 2 - 0.4;

BlockPos step(BlockPos const& pos, int facing, int times = 1) {
    return {pos.x + steps[facing][0] * times, pos.y + steps[facing][1] * times, pos.z + steps[facing][2] * times};
}

// FlagBlock.toBlock: surface pixels (a, b along the face, d out of it) to block pixels.
glm::dvec3 toBlock(int facing, double a, double b, double d) {
    switch (facing) {
    case 0: return {a, 16 - d, b};
    case 1: return {a, d, b};
    case 2: return {a, b, 16 - d};
    case 3: return {a, b, d};
    case 4: return {16 - d, b, a};
    default: return {d, b, a};
    }
}

glm::dvec3 hinge(BlockPos const& lower, int facing, int cell) {
    const auto p = toBlock(facing, (cell & 3) * 4 + 2, (cell >> 2) * 4 + 2, hingeDepth) / 16.0;
    return glm::dvec3(lower.x, lower.y, lower.z) + p;
}

Block const* flagBlock(char const* name, int facing, int cell) {
    const auto block = Block::tryGetFromRegistry(HashedString(name), {{"cosmos:facing", facing}, {"cosmos:cell", cell}});
    return block ? block.as_ptr() : nullptr;
}

struct Shape {
    int facing = -1, cell = -1;
    bool placed() const { return facing >= 0 && facing < itemPose; }
};
// The facing and cell of either half. Block data holds the index of each state's value rather than
// the value, so the blocks are looked up by asking the registry for every combination once.
std::map<std::pair<bool, int>, Shape> shapes;
Shape shapeOf(Block const& block, bool top) {
    if (shapes.empty())
        for (const bool half : {false, true})
            for (int facing = 0; facing < (half ? itemPose : itemPose + 1); ++facing)
                for (int cell = 0; cell < 16; ++cell)
                    if (const auto* known = flagBlock(half ? topName : flagName, facing, cell)) shapes[{half, int(known->mData)}] = {facing, cell};
    const auto found = shapes.find({top, int(block.mData)});
    return found == shapes.end() ? Shape{} : found->second;
}

bool replaceable(BlockSource& region, BlockPos const& pos) {
    const auto& block = region.getBlock(pos);
    return block.isAir() || block.getBlockType().canBeBuiltOver(block, region, pos);
}
bool sturdy(BlockSource& region, BlockPos const& pos) { return region.getBlock(pos).mCachedComponentData->mIsSolid; }

void setBlock(BlockSource& region, BlockPos const& pos, Block const& block) {
    BlockChangeContext context{};
    region.setBlock(pos, block, 3, nullptr, context);
}
Block const& air() {
    static Block const* block = javaBlock("minecraft:air");
    return *block;
}

// FlagBlockEntity.windScale: full in the overworld, half in the nether and the end, a quarter on
// Mars, none elsewhere. The cloth's skin_id carries it as a level (3, 2, 1, 0) with the cell.
int windLevel(BlockSource& region) {
    auto& dimension = region.getDimension();
    const int id = int(dimension.getDimensionId());
    if (id == 0) return 3;
    if (id == 1 || id == 2) return 2;
    return dimensionKey(id, *dimension.mName).find("mars") != std::string::npos ? 1 : 0;
}

void fire(Actor& actor, std::string const& event) {
    VariantParameterList params{};
    params.mSelf = &actor;
    ActorDefinitionDescriptor::executeEvent(actor, event, params);
}

Actor* findCloth(BlockSource& region, glm::dvec3 at) {
    const AABB box(Vec3(float(at.x - 0.3), float(at.y - 0.3), float(at.z - 0.3)), Vec3(float(at.x + 0.3), float(at.y + 0.3), float(at.z + 0.3)));
    for (auto* actor : region.getEntities(box, 0))
        if (actor && actor->getTypeName() == clothName) return actor;
    return nullptr;
}

// The cloth's pose (mark_variant): an upright pole's turn, or which way a pole on its side points.
int poseOf(int facing, int rotation) {
    switch (facing) {
    case 2: return 16;
    case 3: return 17;
    case 5: return 18;
    case 4: return 19;
    default: return rotation & 15;
    }
}

Actor* spawnCloth(Level& level, BlockSource& region, BlockPos const& lower, int facing, int cell, int rotation, int color) {
    const auto at = hinge(lower, facing, cell);
    auto* cloth = level.getSpawner().spawnMob(region, ActorDefinitionIdentifier(std::string(clothName)), nullptr,
                                              Vec3(float(at.x), float(at.y), float(at.z)), false, false, false);
    if (!cloth) {
        ll::mod::NativeMod::current()->getLogger().warn("Could not add the cloth of the flag at {} {} {}", lower.x, lower.y, lower.z);
        return nullptr;
    }
    // Spawning turns mobs at random; the cloth's animation cancels whatever is left of it.
    cloth->setRotationWrapped(Vec2(0, 0));
    cloth->setYHeadRot(0);
    fire(*cloth, "cosmos:pose_" + std::to_string(poseOf(facing, rotation)));
    fire(*cloth, "cosmos:seed_" + std::to_string(windLevel(region) * 16 + cell));
    fire(*cloth, "cosmos:color_" + std::to_string(color));
    return cloth;
}

// Bedrock banners keep their base colour in their data value, black 0 to white 15: the reverse of
// Java's dye order, which the cloth's variant follows (plus one; 0 is no banner).
ItemStack banner(int variant) {
    ItemStack stack;
    stack.reinit(bannerName, 1, short(15 - (variant - 1)));
    return stack;
}
ItemStack flagItem() {
    ItemStack stack;
    stack.reinit(flagName, 1, 0);
    return stack;
}
// Breaking in creative drops nothing; the block change does not say who broke it.
bool creativeNear(Level& level, int dimension, BlockPos const& pos) {
    bool found = false;
    level.forEachPlayer([&](Player& player) {
        const auto& at = player.getPosition();
        const glm::dvec3 away(at.x - pos.x, at.y - pos.y, at.z - pos.z);
        found = found || (player.isCreative() && int(player.getDimensionId()) == dimension && glm::dot(away, away) < 144);
        return !found;
    });
    return found;
}
void giveBack(Player& player, ItemStack stack) {
    if (!player.add(stack)) player.drop(stack, false);
}

struct Pending {
    int dimension;
    BlockPos target;
    int facing, cell, rotation;
    std::uint64_t tick;
};
enum class Kind { Placed, LowerGone, TopGone, Unsupported };
struct Job {
    Kind kind;
    int dimension;
    BlockPos pos;
    int facing = 1, cell = 5;
};

// Recursive: blocks set while working through the jobs come straight back as events.
std::recursive_mutex jobsMutex;
std::vector<Pending> pending;
std::vector<Job> jobs;
std::uint64_t lastTick = 0;
std::map<std::string, std::uint64_t> handled; // When each player last changed a banner.
ll::event::ListenerPtr interactListener, changeListener;

void onInteract(ll::event::PlayerInteractBlockEvent& event) {
    auto& player = event.self();
    if (player.getLevel().isClientSide()) return;
    auto& region = player.getDimensionBlockSource();
    const auto pos = event.blockPos();
    const auto& clicked = region.getBlock(pos);
    const auto name = clicked.getTypeName();
    auto& item = event.item();
    const auto held = item.isNull() ? std::string() : item.getTypeName();

    if (name == flagName || name == topName) {
        // FlagBlock.interact: on either half, a banner goes on the cloth and an empty hand while
        // sneaking takes it off. One pole a block here, so another flag does nothing.
        const auto shape = shapeOf(clicked, name == topName);
        if (!shape.placed()) return;
        const int facing = shape.facing, cell = shape.cell;
        const auto lower = name == flagName ? pos : step(pos, facing, -1);
        if (region.getBlock(lower).getTypeName() != flagName) return;
        const auto at = hinge(lower, facing, cell);
        if (held == flagName) {
            event.cancel();
            return;
        }
        const bool putOn = held == bannerName, takeOff = held.empty() && player.isSneaking();
        if (!putOn && !takeOff) return;
        // Holding the button repeats the click, which would swap the banner straight back.
        auto& last = handled[player.getRealName()];
        if (last != 0 && lastTick < last + 6) {
            last = lastTick;
            event.cancel();
            return;
        }
        if (putOn) {
            event.cancel();
            // Only the base colour shows; a banner with patterns stays in the hand so they are not lost.
            if (item.mUserData && (item.mUserData->contains("Patterns") || item.mUserData->contains("Type"))) return;
            const int dye = std::clamp(15 - int(item.getAuxValue()), 0, 15);
            auto* cloth = findCloth(region, at);
            if (!cloth) cloth = spawnCloth(player.getLevel(), region, lower, facing, cell, 0, 0);
            if (!cloth) return;
            const int old = cloth->getVariant();
            last = lastTick;
            fire(*cloth, "cosmos:color_" + std::to_string(dye + 1));
            if (!player.isCreative()) item.remove(1);
            if (old > 0) giveBack(player, banner(old));
            player.sendInventory(false);
        } else {
            auto* cloth = findCloth(region, at);
            if (!cloth || cloth->getVariant() <= 0) return;
            event.cancel();
            const int old = cloth->getVariant();
            last = lastTick;
            fire(*cloth, "cosmos:color_0");
            giveBack(player, banner(old));
            player.sendInventory(false);
        }
        return;
    }

    if (held != flagName) return;
    const int face = int(event.face());
    if (face < 0 || face > 5) return;
    // FlagBlock.getStateForPlacement: on a sturdy face, with room for the top half.
    const auto target = replaceable(region, pos) ? pos : step(pos, face);
    if (!sturdy(region, step(target, face, -1)) || !replaceable(region, target) || !replaceable(region, step(target, face))) {
        event.cancel();
        return;
    }
    // FlagBlock.cellOf: which 4x4 cell of the face was clicked.
    const auto& click = event.clickPos();
    glm::dvec3 local(click.x - pos.x, click.y - pos.y, click.z - pos.z);
    if (local.x < -0.01 || local.x > 1.01 || local.y < -0.01 || local.y > 1.01 || local.z < -0.01 || local.z > 1.01)
        local = glm::dvec3(click.x, click.y, click.z); // Given relative to the block.
    double a = local.x, b = local.z;
    if (face == 4 || face == 5) a = local.z, b = local.y;
    else if (face == 2 || face == 3) a = local.x, b = local.y;
    const int u = std::clamp(int(std::floor(a * 4)), 0, 3), v = std::clamp(int(std::floor(b * 4)), 0, 3);
    // FlagBlock.setPlacedBy: the standing banner's 16 turns, from the placer's yaw.
    const int rotation = int(std::floor((180.0 + player.getRotation().y) * 16 / 360 + 0.5)) & 15;
    std::scoped_lock lock(jobsMutex);
    std::erase_if(pending, [&](Pending const& p) { return p.dimension == int(player.getDimensionId()) && p.target == target; });
    pending.push_back({int(player.getDimensionId()), target, face, u + 4 * v, rotation, lastTick});
}

void onChanged(ll::event::BlockChangedEvent& event) {
    if (event.layer() != 0) return;
    auto& region = event.blockSource();
    if (region.getILevel().isClientSide()) return;
    const auto& before = event.previousBlock();
    const auto& after = event.newBlock();
    const auto& was = before.getTypeName();
    const auto& now = after.getTypeName();
    const int dimension = int(region.getDimensionId());
    std::scoped_lock lock(jobsMutex);
    if (now == flagName && was != flagName && shapeOf(after, false).facing == itemPose)
        jobs.push_back({Kind::Placed, dimension, event.pos()});
    else if ((was == flagName && now != flagName) || (was == topName && now != topName)) {
        const bool top = was == topName;
        if (const auto shape = shapeOf(before, top); shape.placed())
            jobs.push_back({top ? Kind::TopGone : Kind::LowerGone, dimension, event.pos(), shape.facing, shape.cell});
    }
    else if (before.mCachedComponentData->mIsSolid && !after.mCachedComponentData->mIsSolid)
        jobs.push_back({Kind::Unsupported, dimension, event.pos()});
}

void finishPlaced(Level& level, BlockSource& region, Job const& job) {
    const auto& block = region.getBlock(job.pos);
    if (block.getTypeName() != flagName || shapeOf(block, false).facing != itemPose) return;
    int facing = 1, cell = 5, rotation = 0;
    const auto found = std::find_if(pending.begin(), pending.end(), [&](Pending const& p) { return p.dimension == job.dimension && p.target == job.pos; });
    if (found != pending.end()) {
        facing = found->facing, cell = found->cell, rotation = found->rotation;
        pending.erase(found);
    }
    const auto upper = step(job.pos, facing);
    const auto* lowerBlock = flagBlock(flagName, facing, cell);
    const auto* topBlock = flagBlock(topName, facing, cell);
    if (!lowerBlock || !topBlock || !sturdy(region, step(job.pos, facing, -1)) || !replaceable(region, upper)) {
        // No room (placed by other means): give it back as an item.
        setBlock(region, job.pos, air());
        level.getSpawner().spawnItem(region, flagItem(), nullptr, Vec3(job.pos.x + 0.5f, job.pos.y + 0.5f, job.pos.z + 0.5f), 0);
        return;
    }
    setBlock(region, job.pos, *lowerBlock);
    setBlock(region, upper, *topBlock);
    if (auto* old = findCloth(region, hinge(job.pos, facing, cell))) old->remove();
    spawnCloth(level, region, job.pos, facing, cell, rotation, 0);
}

void process(Level& level, BlockSource& region, Job const& job) {
    switch (job.kind) {
    case Kind::Placed: finishPlaced(level, region, job); break;
    case Kind::LowerGone: {
        // FlagBlock.onRemove: the top goes too, and the banner drops.
        const auto upper = step(job.pos, job.facing);
        if (region.getBlock(upper).getTypeName() == topName) setBlock(region, upper, air());
        if (auto* cloth = findCloth(region, hinge(job.pos, job.facing, job.cell))) {
            if (const int variant = cloth->getVariant(); variant > 0 && !creativeNear(level, job.dimension, job.pos))
                level.getSpawner().spawnItem(region, banner(variant), nullptr, Vec3(job.pos.x + 0.5f, job.pos.y + 0.5f, job.pos.z + 0.5f), 0);
            cloth->remove();
        }
        break;
    }
    case Kind::TopGone: {
        // FlagBlock.updateShape: without its top half the pole goes. Only the lower half has loot
        // (so an explosion that takes both drops one), hence the drop here.
        const auto lower = step(job.pos, job.facing, -1);
        if (region.getBlock(lower).getTypeName() != flagName) return;
        setBlock(region, lower, air());
        if (!creativeNear(level, job.dimension, job.pos))
            level.getSpawner().spawnItem(region, flagItem(), nullptr, Vec3(lower.x + 0.5f, lower.y + 0.5f, lower.z + 0.5f), 0);
        break;
    }
    case Kind::Unsupported:
        // FlagBlock.canSurvive: a flag whose support is gone drops.
        for (int facing = 0; facing < 6; ++facing) {
            const auto pos = step(job.pos, facing);
            const auto& block = region.getBlock(pos);
            if (block.getTypeName() != flagName || shapeOf(block, false).facing != facing) continue;
            setBlock(region, pos, air());
            level.getSpawner().spawnItem(region, flagItem(), nullptr, Vec3(pos.x + 0.5f, pos.y + 0.5f, pos.z + 0.5f), 0);
        }
        break;
    }
}
}

bool installFlags() {
    auto& bus = ll::event::EventBus::getInstance();
    if (!interactListener) interactListener = bus.emplaceListener<ll::event::PlayerInteractBlockEvent>(onInteract);
    if (!changeListener) changeListener = bus.emplaceListener<ll::event::BlockChangedEvent>(onChanged);
    return interactListener && changeListener;
}

void removeFlags() {
    auto& bus = ll::event::EventBus::getInstance();
    if (interactListener) bus.removeListener(interactListener);
    if (changeListener) bus.removeListener(changeListener);
    interactListener.reset();
    changeListener.reset();
    clearFlags();
}

void updateFlags(Level& level, std::uint64_t tick) {
    std::vector<Job> work;
    {
        std::scoped_lock lock(jobsMutex);
        lastTick = tick;
        work.swap(jobs);
    }
    if (work.empty()) {
        std::scoped_lock lock(jobsMutex);
        std::erase_if(pending, [&](Pending const& p) { return p.tick + 40 < tick; });
        return;
    }
    // A block source per dimension, from a player there (flags change where players are).
    std::map<int, BlockSource*> regions;
    level.forEachPlayer([&](Player& player) {
        regions.emplace(int(player.getDimensionId()), &player.getDimensionBlockSource());
        return true;
    });
    for (const auto& job : work) {
        const auto found = regions.find(job.dimension);
        if (found == regions.end()) continue;
        // Changes made here come back as events; they are handled next tick.
        std::scoped_lock lock(jobsMutex);
        process(level, *found->second, job);
    }
}

void clearFlags() {
    std::scoped_lock lock(jobsMutex);
    pending.clear();
    jobs.clear();
    handled.clear();
    shapes.clear(); // The next world has its own block registry.
}
}
