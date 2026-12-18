#include "integration/minecraft/Ship.h"
#include "integration/minecraft/FlightLog.h"
#include "integration/minecraft/Gameplay.h"
#include "integration/minecraft/PlanetDimension.h"
#include "integration/minecraft/SpaceDimension.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/input/KeyInputEvent.h"
#include "ll/api/mod/NativeMod.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/deps/core/math/Vec2.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/world/actor/ActorDefinitionIdentifier.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/actor/Mob.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/item/ItemStack.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/Spawner.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/phys/AABB.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <numbers>
#include <set>
#include <string>
#include <utility>

namespace cosmos {
namespace {
using flight::Quat;
using flight::Vec;
constexpr std::string_view shipType = "cosmos:steel_ship";
constexpr double degree = std::numbers::pi / 180;

auto& logger() { return ll::mod::NativeMod::current()->getLogger(); }
Vec vec(Vec3 const& v) { return {v.x, v.y, v.z}; }
Vec3 vec(Vec const& v) { return Vec3(float(v.x), float(v.y), float(v.z)); }

// ---- The pilot's hands (this client's keyboard and mouse) ----
constexpr int keySpace = 0x20, keyW = 0x57, keyA = 0x41, keyS = 0x53, keyD = 0x44, keyX = 0x58, keyV = 0x56;
constexpr int keyControl = 0x11, keyLeftControl = 0xA2, keyRightControl = 0xA3;
struct Hands {
    std::atomic<bool> up{false}, down{false}, left{false}, right{false}, throttle{false}, brake{false}, control{false}, look{false};
    std::atomic<bool> turnAround{false}, toggleLook{false}; // Pressed since the last tick.
    void release() { up = down = left = right = throttle = brake = control = look = turnAround = toggleLook = false; }
    flight::Keys keys() const { return {up, down, left, right, throttle, brake, control}; }
} hands;
ll::event::ListenerPtr keyListener;
// This machine's player flies a ship, or is taking one to another dimension.
std::atomic<bool> aboard{false};

std::mutex mouseMutex;
struct Mouse {
    double yaw = 0, pitch = 0; // Since the last tick.
    bool freeLook = false, recentering = false;
    HeadTurn head;
} mouse;

void onKey(ll::event::KeyInputEvent& event) {
    const int key = event.keyCode();
    bool down = event.isDown();
    if (down)
        if (auto client = ll::service::getClientInstance(); client && client->isShowingMenu()) down = false;
    switch (key) {
    case keySpace:
        hands.throttle = down;
        // Jumping makes a rider get off in Bedrock, so the game doesn't hear of it. Releases still
        // go through, and so do presses meant for a menu.
        if (down && aboard) event.cancel();
        break;
    case keyW: hands.up = down; break;
    case keyS: hands.down = down; break;
    case keyA: hands.left = down; break;
    case keyD: hands.right = down; break;
    case keyX:
        if (down && !hands.brake && hands.control) hands.turnAround = true;
        hands.brake = down;
        break;
    case keyV:
        if (down && !hands.look) hands.toggleLook = true;
        hands.look = down;
        break;
    case keyControl:
    case keyLeftControl:
    case keyRightControl: hands.control = down; break;
    default: break;
    }
}

// Only the pilot on this machine has keys to read.
bool isLocalPilot(Player& player) {
    auto client = ll::service::getClientInstance();
    if (!client) return true;
    auto* local = client->getLocalPlayer();
    if (!local) return true;
    return local->getOrCreateUniqueID() == player.getOrCreateUniqueID();
}

// ---- Simulation (server thread) ----
struct Sim {
    flight::Ship ship;
    flight::Stick stick;
    std::int64_t pilot = 0; // 0: nobody.
    Vec placed{};           // Where the entity was put last.
    bool awaited = false;   // Its pilot is still changing dimension.
    std::optional<flight::Ship::Request> request;
};
std::map<std::int64_t, Sim> sims;
std::map<std::int64_t, flight::Ship> stowed; // By pilot, between dimensions.
std::set<std::int64_t> removed;               // Entities taken out of the world, until it forgets them.

std::atomic<std::int64_t> ridden{0};
std::atomic<std::int64_t> riddenAt{0}; // steady_clock, in milliseconds.
std::int64_t milliseconds() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---- What the picture sees ----
struct Track {
    std::string dimension;
    std::deque<std::pair<double, flight::Pose>> poses; // By tick.
    std::optional<Quat> arrival;
};
std::mutex trackMutex;
std::map<std::int64_t, Track> tracks;
double newestTick = -1, clockNow = -1;
std::chrono::steady_clock::time_point newestAt;

void show(std::int64_t id, std::string const& dimension, std::uint64_t tick, flight::Pose const& pose) {
    std::scoped_lock lock(trackMutex);
    auto& track = tracks[id];
    if (track.dimension != dimension) track.poses.clear(), track.dimension = dimension;
    track.poses.emplace_back(double(tick), pose);
    while (track.poses.size() > 10) track.poses.pop_front();
}

std::optional<ShipSight> sight(std::int64_t id, Track const& track) {
    const auto& poses = track.poses;
    if (poses.empty()) return std::nullopt;
    ShipSight out{id, poses.back().second, track.arrival};
    if (clockNow <= poses.front().first) out.pose = poses.front().second;
    else
        for (std::size_t i = 0; i + 1 < poses.size(); ++i)
            if (clockNow < poses[i + 1].first) {
                out.pose = flight::mix(poses[i].second, poses[i + 1].second, (clockNow - poses[i].first) / (poses[i + 1].first - poses[i].first));
                break;
            }
    return out;
}

// ---- The world around a ship ----
flight::Obstacles obstaclesOf(BlockSource& region) {
    return [&region](Vec low, Vec high) {
        std::vector<::AABB> found;
        static_cast<BlockSource const&>(region).fetchAABBs(found, ::AABB(vec(low), vec(high)), false);
        std::vector<flight::Box> out;
        out.reserve(found.size());
        for (const auto& box : found) out.push_back({vec(box.min), vec(box.max)});
        return out;
    };
}

// The closest body with a dimension to enter, once the ship is near enough to matter.
std::optional<flight::Planet> planetNear(StarSystem const& system, Vec at, double tick) {
    std::optional<flight::Planet> best;
    double nearest = 1e18;
    for (std::size_t i = 0; i < system.bodies.size(); ++i) {
        const auto& body = system.bodies[i];
        if (!body.landing || !planetDimensionId(body.landing->dimension)) continue;
        const auto center = bodyCenter(system, i, tick);
        const double distance = glm::distance(center, at);
        if (distance >= nearest) continue;
        nearest = distance;
        best = flight::Planet{int(i), center, bodyRotation(system, i, tick), body.edge, body.landing->horizon};
    }
    if (best && best->reach(at) > best->approach()) best.reset();
    return best;
}

// The name ships are kept under: the star system's dimension, or the planet's.
std::string placeName(int dimension, std::string const& name) {
    const auto* system = systemInDimension(dimension, name);
    return system ? system->dimension : dimensionKey(dimension, name);
}

Quat heading(double yawDegrees) { return glm::angleAxis(-(yawDegrees + 180) * degree, Vec(0, 1, 0)); }
double yawOf(Quat const& rotation) {
    const Vec ahead = rotation * Vec(0, 0, -1), up = rotation * Vec(0, 1, 0);
    // Pointing straight up or down, the belly or the roof tells the way.
    const Vec flat = std::abs(ahead.y) < 0.999 ? ahead : ahead.y > 0 ? -up : up;
    return std::atan2(-flat.x, flat.z) / degree;
}

// `turn` the entity too: not under this client's pilot, whose view is the mouse and must not follow.
void place(Actor& ship, Sim& sim, bool turn) {
    const Vec at = sim.ship.position, from = vec(ship.getPosition());
    const Vec step = at - from;
    if (glm::dot(step, step) > 1e-12) ship.move(vec(step));
    // The flight has its own collisions; the entity just follows.
    if (glm::distance(vec(ship.getPosition()), at) > 0.05) ship._setPos(vec(at));
    if (turn) {
        const float yaw = float(yawOf(sim.ship.rotation));
        ship.setRotationWrapped(Vec2(0, yaw));
        ship.setYHeadRot(yaw);
    }
    const_cast<Vec3&>(ship.getPosDelta()) = Vec3(0, 0, 0);
    ship.setFallDistance(0);
    sim.placed = vec(ship.getPosition());
}

void leaveShip(Level& level, Actor& ship, Sim& sim) {
    auto* player = level.getPlayer(ActorUniqueID(sim.pilot));
    if (!player || player->getVehicle() || !player->isAlive() || &player->getDimension() != &ship.getDimension()) return;
    const Vec exit = sim.ship.position + sim.ship.rotation * flight::exitPoint;
    if (glm::distance(vec(player->getPosition()), sim.ship.position) > 8) return;
    logger().info("{} left the ship{}", player->getRealName(), hands.throttle ? " with Space held" : "");
    player->teleport(vec(exit), player->getDimensionId(), Vec2(0, float(yawOf(sim.ship.rotation))));
}

void fly(Level& level, Actor& actor, Player* pilot, std::uint64_t tick) {
    const auto id = actor.getOrCreateUniqueID().rawID;
    auto& region = actor.getDimensionBlockSource();
    const int dimension = int(actor.getDimensionId());
    const auto* system = systemInDimension(dimension, "");
    const auto key = placeName(dimension, *actor.getDimension().mName);

    const bool known = sims.contains(id);
    auto& sim = sims[id];
    if (!known) {
        sim.ship.position = vec(actor.getPosition());
        sim.ship.rotation = heading(actor.getRotation().y);
        if (!system) sim.ship.settle();
        sim.ship.resetPose(pilot != nullptr);
        sim.placed = sim.ship.position;
    } else if (const Vec now = vec(actor.getPosition()); glm::distance(now, sim.placed) > 0.5) {
        logFlight(std::format("E,ship {} moved by something else from {:.2f} {:.2f} {:.2f} to {:.2f} {:.2f} {:.2f}", id, sim.placed.x, sim.placed.y, sim.placed.z, now.x,
                              now.y, now.z));
        sim.ship.position = now; // Something else moved it, such as /tp.
    }
    const auto pilotId = pilot ? pilot->getOrCreateUniqueID().rawID : 0;
    if (sim.awaited) {
        if (pilot && isLocalPilot(*pilot)) {
            std::scoped_lock lock(mouseMutex);
            mouse.yaw = mouse.pitch = 0;
        }
        place(actor, sim, false);
        show(id, key, tick, sim.ship.pose());
        return;
    }
    if (sim.pilot && !pilotId) leaveShip(level, actor, sim);
    const bool boarded = pilotId && sim.pilot != pilotId;
    sim.pilot = pilotId;

    const bool local = pilot && isLocalPilot(*pilot);
    if (local) {
        std::scoped_lock lock(mouseMutex);
        if (boarded) mouse = {}, sim.stick.reset(), hands.turnAround = hands.toggleLook = false;
        sim.stick.look(std::exchange(mouse.yaw, 0), std::exchange(mouse.pitch, 0));
        if (hands.toggleLook.exchange(false)) mouse.freeLook = !mouse.freeLook, mouse.recentering = !mouse.freeLook;
    }
    sim.stick.advance();

    const double strayed = glm::distance(vec(actor.getPosition()), sim.placed);
    int planet = -1;
    const int x = int(std::floor(sim.ship.position.x)), z = int(std::floor(sim.ship.position.z));
    // Over ground that isn't loaded yet the ship waits; space has nothing to run into.
    if ((system && pilot) || region.hasChunksAt(BlockPos(x, 0, z), 4, false)) {
        flight::World world;
        world.space = system != nullptr;
        world.gravity = dimensionGravity(key);
        world.obstacles = obstaclesOf(region);
        if (system) world.planet = planetNear(*system, sim.ship.position, double(tick));
        if (world.planet) planet = world.planet->id;
        if (local && hands.turnAround.exchange(false)) sim.ship.startTurn(world, true);
        const auto axes = local ? flight::axes(hands.keys(), sim.stick, world.space, sim.ship.engaged()) : flight::Axes{};
        sim.ship.step(world, axes, pilot != nullptr);
        if (auto request = sim.ship.takeRequest()) sim.request = request;
        place(actor, sim, !local);
    }
    if (pilot) {
        const auto& s = sim.ship;
        const Vec ahead = s.rotation * Vec(0, 0, -1), up = s.rotation * Vec(0, 1, 0), rider = vec(pilot->getPosition()) - s.position;
        std::string keys;
        for (const auto& [down, name] : {std::pair{hands.up.load(), 'W'}, {hands.left.load(), 'A'}, {hands.down.load(), 'S'}, {hands.right.load(), 'D'},
                                         {hands.throttle.load(), '_'}, {hands.brake.load(), 'X'}, {hands.control.load(), '^'}})
            if (down) keys += name;
        logFlight(std::format("S,{},{},{},{},{},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.4f},{:.3f},{},{},{},{:.3f},{:.2f},{:.2f},{:.2f}",
                              tick, id, dimension, local ? "local" : "remote", keys, sim.stick.roll(), sim.stick.pitch(), s.position.x, s.position.y, s.position.z,
                              s.velocity.x, s.velocity.y, s.velocity.z, ahead.x, ahead.y, ahead.z, up.x, up.y, up.z, s.landing(), int(s.engaged()), int(s.locked()), planet,
                              strayed, rider.x, rider.y, rider.z));
    }
    show(id, key, tick, sim.ship.pose());
}
}

bool isShip(Actor const& actor) { return actor.getTypeName() == shipType; }

void updateShips(Level& level, std::uint64_t tick) {
    std::map<std::int64_t, Player*> pilots;
    level.forEachPlayer([&](Player& player) {
        if (auto* vehicle = player.getVehicle(); vehicle && isShip(*vehicle)) pilots[vehicle->getOrCreateUniqueID().rawID] = &player;
        return true;
    });
    std::vector<Actor*> ships;
    for (auto* actor : level.getRuntimeActorList())
        if (actor && isShip(*actor) && actor->isAlive() && !removed.contains(actor->getOrCreateUniqueID().rawID)) ships.push_back(actor);
    std::set<std::int64_t> seen;
    for (auto* ship : ships) {
        const auto id = ship->getOrCreateUniqueID().rawID;
        const auto pilot = pilots.find(id);
        seen.insert(id);
        fly(level, *ship, pilot == pilots.end() ? nullptr : pilot->second, tick);
    }
    std::erase_if(sims, [&](auto const& entry) { return !seen.contains(entry.first); });
    bool here = false;
    for (const auto& [id, pilot] : pilots) here = here || isLocalPilot(*pilot);
    if (!here && !stowed.empty())
        level.forEachPlayer([&](Player& player) {
            here = here || (stowed.contains(player.getOrCreateUniqueID().rawID) && isLocalPilot(player));
            return true;
        });
    aboard = here;
    std::scoped_lock lock(trackMutex);
    std::erase_if(tracks, [&](auto const& entry) { return !seen.contains(entry.first); });
    newestTick = double(tick);
    newestAt = std::chrono::steady_clock::now();
}

// ---- Changing dimension --------------------------------------------------------------------------
std::optional<flight::Ship::Request> takeShipRequest(Actor const& ship) {
    const auto it = sims.find(const_cast<Actor&>(ship).getOrCreateUniqueID().rawID);
    return it == sims.end() ? std::nullopt : std::exchange(it->second.request, std::nullopt);
}

Vec shipPosition(Actor const& ship) {
    const auto it = sims.find(const_cast<Actor&>(ship).getOrCreateUniqueID().rawID);
    return it == sims.end() ? vec(ship.getPosition()) : it->second.ship.position;
}

void stowShip(Player& pilot, Actor& ship) {
    const auto id = ship.getOrCreateUniqueID().rawID;
    if (const auto it = sims.find(id); it != sims.end()) {
        stowed[pilot.getOrCreateUniqueID().rawID] = it->second.ship;
        sims.erase(it);
    }
    removed.insert(id);
    pilot.stopRiding(true, false, false, true);
    ship.remove();
}

std::optional<std::int64_t> boardNewShip(Player& player, Arrival const& arrival) {
    auto& region = player.getDimensionBlockSource();
    const auto& at = arrival.position;
    if (!region.hasChunksAt(BlockPos(int(std::floor(at.x)), 0, int(std::floor(at.z))), 4, false)) return std::nullopt;
    auto* actor = player.getLevel().getSpawner().spawnMob(region, ActorDefinitionIdentifier(std::string(shipType)), nullptr, vec(at), false,
                                                          false, false);
    if (!actor) return std::nullopt;
    const auto id = actor->getOrCreateUniqueID().rawID;
    auto& sim = sims[id];
    const auto pilot = player.getOrCreateUniqueID().rawID;
    if (const auto it = stowed.find(pilot); it != stowed.end()) {
        sim.ship = it->second;
        stowed.erase(it);
    } else {
        sim.ship.rotation = heading(player.getRotation().y);
    }
    sim.ship.arrive(at, arrival.align, arrival.space);
    sim.ship.resetPose(true);
    sim.pilot = pilot;
    sim.awaited = true;
    place(*actor, sim, true);
    {
        std::scoped_lock lock(trackMutex);
        tracks[id].arrival = arrival.align;
    }
    const bool seated = player.startRiding(*actor, true);
    logFlight(std::format("E,new ship {} in dimension {} at {:.2f} {:.2f} {:.2f}, boarded {}", id, int(player.getDimensionId()), at.x, at.y, at.z, seated));
    return id;
}

Seat seatOf(Player& player, std::int64_t ship) {
    auto* actor = player.getLevel().fetchEntity(ActorUniqueID(ship), false);
    if (!actor || !actor->isAlive() || !sims.contains(ship)) return Seat::Gone;
    if (player.getVehicle() != actor) return Seat::Out;
    // The client may miss that it rides. (Without the camera hook there is nothing to compare with.)
    if (isLocalPilot(player) && riddenAt != 0) {
        if (milliseconds() - riddenAt > 250) return Seat::Loading;
        if (ridden != ship) return Seat::Unseen;
    }
    return Seat::Taken;
}

void seatAgain(Player& player, std::int64_t ship) {
    auto* actor = player.getLevel().fetchEntity(ActorUniqueID(ship), false);
    if (!actor) return;
    if (player.getVehicle()) player.stopRiding(true, false, false, false);
    const bool seated = player.startRiding(*actor, true);
    logFlight(std::format("E,boarding ship {} again: {}", ship, seated));
}

void holdShip(std::int64_t ship, bool hold) {
    if (const auto it = sims.find(ship); it != sims.end()) it->second.awaited = hold;
}

void returnShip(Player& player) {
    stowed.erase(player.getOrCreateUniqueID().rawID);
    ItemStack item;
    item.reinit(shipType, 1, 0);
    if (!player.add(item)) player.drop(item, false);
    player.sendInventory(false);
    logger().warn("Could not bring {}'s ship along: it is back in their inventory", player.getRealName());
}

// ---- For the picture ------------------------------------------------------------------------------
void advanceShipClock(double seconds) {
    std::scoped_lock lock(trackMutex);
    if (newestTick < 0) return;
    // Between the two newest ticks, at an even pace: ticks don't arrive evenly.
    const double since = std::chrono::duration<double>(std::chrono::steady_clock::now() - newestAt).count() * 20;
    const double target = newestTick - 1 + std::min(since, 1.5);
    clockNow += std::clamp(seconds, 0.0, 0.25) * 20;
    const double error = target - clockNow;
    if (std::abs(error) > 5) clockNow = target;
    else clockNow += error * (1 - std::exp(-seconds * 4));
}

double shipClockBehind() {
    std::scoped_lock lock(trackMutex);
    return newestTick - clockNow;
}

std::vector<ShipSight> shipsIn(int id, std::string const& name) {
    const auto dimension = placeName(id, name);
    std::scoped_lock lock(trackMutex);
    std::vector<ShipSight> out;
    for (const auto& [id, track] : tracks)
        if (track.dimension == dimension)
            if (auto seen = sight(id, track)) out.push_back(*seen);
    return out;
}

std::optional<ShipSight> shipSight(std::int64_t id) {
    std::scoped_lock lock(trackMutex);
    const auto it = tracks.find(id);
    return it == tracks.end() ? std::nullopt : sight(id, it->second);
}

void steerShip(double yaw, double pitch, double seconds) {
    std::scoped_lock lock(mouseMutex);
    if (mouse.freeLook) {
        mouse.head.yaw = std::remainder(mouse.head.yaw + yaw, 360.0);
        mouse.head.pitch = std::clamp(mouse.head.pitch + pitch, -90.0, 90.0);
        return;
    }
    mouse.yaw += yaw, mouse.pitch += pitch;
    if (!mouse.recentering) return;
    // SpaceShipMouse.easeToward: a fifth of the way back each tick.
    const double left = std::pow(0.8, seconds * 20);
    mouse.head.yaw *= left, mouse.head.pitch *= left;
    if (std::abs(mouse.head.yaw) < 0.2 && std::abs(mouse.head.pitch) < 0.2) mouse.head = {}, mouse.recentering = false;
}

HeadTurn pilotHead() {
    std::scoped_lock lock(mouseMutex);
    return mouse.head;
}

void releaseShipKeys() { hands.release(); }

void noteRidden(std::int64_t ship) {
    ridden = ship;
    riddenAt = milliseconds();
}

// ---- Setup ----------------------------------------------------------------------------------------
bool installShips() {
    if (!keyListener) {
        try {
            keyListener = ll::event::EventBus::getInstance().emplaceListener<ll::event::KeyInputEvent>(onKey);
        } catch (...) {
            logger().warn("Ship keys unavailable: no key events");
            return false;
        }
    }
    return true;
}

void removeShips() {
    if (keyListener) ll::event::EventBus::getInstance().removeListener(keyListener);
    keyListener.reset();
    clearShips();
}

void clearShips() {
    sims.clear();
    stowed.clear();
    removed.clear();
    aboard = false;
    hands.release();
    {
        std::scoped_lock lock(mouseMutex);
        mouse = {};
    }
    std::scoped_lock lock(trackMutex);
    tracks.clear();
    newestTick = clockNow = -1;
}
}
