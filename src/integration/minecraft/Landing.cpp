#include "integration/minecraft/Landing.h"
#include "integration/minecraft/FlightLog.h"
#include "integration/minecraft/PlanetDimension.h"
#include "integration/minecraft/Ship.h"
#include "integration/minecraft/SpaceDimension.h"
#include "universe/Universe.h"

#include "ll/api/mod/NativeMod.h"
#include "mc/deps/core/math/Vec2.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/effect/EffectDuration.h"
#include "mc/world/effect/MobEffectIds.h"
#include "mc/world/effect/MobEffectInstance.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/LevelSeed64.h"

#include <glm/geometric.hpp>
#include <glm/mat3x3.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

namespace cosmos {
namespace {
// Cosmic Horizons values: a body's dimension box reaches 1.2 times its cube; players arrive at
// max(horizon - 75, horizon / 2).
constexpr double boxScale = 1.2;
// A transfer takes a few ticks to several seconds while the target chunks load.
constexpr std::uint64_t transferTimeout = 400;
// Slow falling keeps survival players alive on the long drop from the arrival height until
// planet gravity is ported. Not Cosmic Horizons behaviour.
constexpr int arrivalFallTicks = 20 * 150;

// Where a ship comes out: over a planet's 0 0, or in space on a body's sunny side, worked out
// when the pilot gets there as the body moves on.
struct ShipMove {
    flight::Vec position;
    flight::Quat align;
    StarSystem const* system = nullptr;
    std::size_t body = 0;
    double height = 1; // Times the horizon.
};
struct Pending {
    int target;
    std::uint64_t since;
    bool landing; // Into a planet (slow falling on arrival).
    std::optional<ShipMove> ship; // Flying a ship, which goes along.
};
struct Falling {
    std::uint64_t since;
};
std::map<std::int64_t, Pending> pending;
std::map<std::int64_t, Falling> falling;
// Pilots who arrived and wait for their ship (its chunk may still be loading).
struct Boarding {
    std::uint64_t since;
    ShipMove ship;
    std::optional<std::int64_t> entity; // Once it is there.
    std::uint64_t made = 0, asked = 0;  // When, and when the pilot was last put on it.
    int seated = 0, tries = 1;
};
std::map<std::int64_t, Boarding> boarding;
constexpr std::uint64_t boardingTimeout = 600, loadingTimeout = 300;
constexpr int firmlySeated = 30; // Ticks.
// Back in space one comes out inside the box that leads down to the planet: it opens again once
// the player has been outside (SpaceshipController.lockLanding).
struct Departed {
    int dimension;
    std::size_t body;
};
std::map<std::int64_t, Departed> departed;

struct Move {
    Player* player;
    glm::dvec3 position;
    glm::dvec3 look;
    int dimension;
    bool landing;
    std::optional<ShipMove> ship;
    std::size_t body = 0; // The one left or entered.
};

bool insideBox(glm::dvec3 point, glm::dvec3 center, glm::dmat3 const& rotation, double half) {
    const auto local = glm::transpose(rotation) * (point - center) / half;
    return std::abs(local.x) <= 1 && std::abs(local.y) <= 1 && std::abs(local.z) <= 1;
}

// Cosmic Horizons drops players from max(horizon - 75, horizon / 2), 925 blocks up. Bedrock's fog
// is a sphere around the camera (Java's is a cylinder), so ground that far below is out of view
// and the player falls through empty sky for over a minute. Arrive 48 blocks above the ground
// instead (a ship 140, to fly in), or just above the build limit where the ground is unknown (the overworld).
double arrivalHeight(Landing const& landing, std::uint64_t seed, double above) {
    const double cosmicHorizons = std::max(landing.horizon - 75, landing.horizon * 0.5);
    if (const auto surface = planetSurface(landing.dimension, seed, 0, 0)) return std::min(cosmicHorizons, *surface + above);
    return std::min(cosmicHorizons, 330.0);
}

// From a body to the system's first star.
glm::dvec3 sunDirection(StarSystem const& system, std::size_t index, double tick) {
    const auto center = bodyCenter(system, index, tick);
    for (std::size_t i = 0; i < system.bodies.size(); ++i)
        if (system.bodies[i].kind == BodyKind::Star && i != index) {
            const auto toStar = bodyCenter(system, i, tick) - center;
            if (glm::length(toStar) > 1e-6) return glm::normalize(toStar);
            break;
        }
    return {0, 1, 0};
}

// ArrivalPoints.spaceArrival: how far out on the sunny side one leaves a body.
double spaceReach(StarSystem const& system, std::size_t index, double tick, double height) {
    const auto& body = system.bodies[index];
    const double surface = body.edge / 2, escape = body.edge * boxScale / 2 * 0.97;
    const double reach = surface + std::max(escape - surface, 1.0) * std::clamp(height, 1.0, 1.2);
    const auto local = glm::abs(glm::transpose(bodyRotation(system, index, tick)) * sunDirection(system, index, tick));
    return reach / std::max({local.x, local.y, local.z, 1e-3});
}

// Where Cosmic Horizons puts a player leaving a body: outside its dimension box on the side
// facing the system's first star, 24 blocks clear.
glm::dvec3 spaceExit(StarSystem const& system, std::size_t index, double tick, glm::dvec3& direction) {
    const auto center = bodyCenter(system, index, tick);
    const auto rotation = bodyRotation(system, index, tick);
    direction = sunDirection(system, index, tick);
    const double entry = system.bodies[index].edge * boxScale / 2;
    double reach = spaceReach(system, index, tick, 1);
    const double step = std::max(8.0, entry * 0.01), limit = entry * 1.8;
    while (reach < limit && insideBox(center + direction * reach, center, rotation, entry)) reach += step;
    reach += 24;
    return center + direction * reach;
}

// A ship flown by its pilot: it says itself when it enters a planet (Ship.takeRequest).
std::optional<Move> plannedShip(Player& player, Actor& ship, double tick, std::uint64_t seed) {
    const int dimension = player.getDimensionId();
    if (const auto* system = systemInDimension(dimension, "")) {
        const auto request = takeShipRequest(ship);
        if (!request || request->planet < 0 || std::size_t(request->planet) >= system->bodies.size()) return std::nullopt;
        const auto& body = system->bodies[request->planet];
        const auto target = body.landing ? planetDimensionId(body.landing->dimension) : std::nullopt;
        if (!target) return std::nullopt;
        const glm::dvec3 at(0.5, arrivalHeight(*body.landing, seed, 140), 0.5);
        return Move{&player, at, {0, 0, 1}, *target, true, ShipMove{at, request->align}};
    }
    const auto name = planetDimensionName(dimension);
    if (name.empty()) return std::nullopt;
    const double height = shipPosition(ship).y;
    for (const auto& system : universe().systems)
        for (std::size_t i = 0; i < system.bodies.size(); ++i) {
            const auto& body = system.bodies[i];
            if (!body.landing || body.landing->dimension != name) continue;
            const auto target = systemDimensionId(system.dimension);
            if (height < body.landing->horizon || !target) return std::nullopt;
            ShipMove move{{}, {}, &system, i, height / body.landing->horizon};
            move.position = bodyCenter(system, i, tick) + sunDirection(system, i, tick) * spaceReach(system, i, tick, move.height);
            return Move{&player, move.position, -sunDirection(system, i, tick), *target, false, move, i};
        }
    return std::nullopt;
}

std::optional<Move> planned(Player& player, double tick, std::uint64_t seed) {
    const int dimension = player.getDimensionId();
    const auto& at = player.getPosition();
    const glm::dvec3 position(at.x, at.y, at.z);

    // In a star system: flying into a body with a dimension lands there.
    if (const auto* system = systemInDimension(dimension, "")) {
        const auto id = player.getOrCreateUniqueID().rawID;
        std::optional<std::size_t> left; // The body just left: not to be fallen into again at once.
        if (const auto it = departed.find(id); it != departed.end()) left = it->second.body;
        for (std::size_t i = 0; i < system->bodies.size(); ++i) {
            const auto& body = system->bodies[i];
            if (!body.landing) continue;
            const auto target = planetDimensionId(body.landing->dimension);
            if (!target) continue;
            if (!insideBox(position, bodyCenter(*system, i, tick), bodyRotation(*system, i, tick), body.edge * boxScale / 2)) continue;
            if (left == i) continue;
            return Move{&player, glm::dvec3(0.5, arrivalHeight(*body.landing, seed, 48), 0.5), glm::dvec3(0, 0, 1), *target, true, std::nullopt};
        }
        return std::nullopt;
    }

    // On a body: above the horizon goes back to space.
    const auto name = planetDimensionName(dimension);
    if (name.empty()) return std::nullopt;
    for (const auto& system : universe().systems)
        for (std::size_t i = 0; i < system.bodies.size(); ++i) {
            const auto& body = system.bodies[i];
            if (!body.landing || body.landing->dimension != name) continue;
            if (position.y < body.landing->horizon) return std::nullopt;
            const auto target = systemDimensionId(system.dimension);
            if (!target) return std::nullopt;
            glm::dvec3 direction;
            const auto exit = spaceExit(system, i, tick, direction);
            return Move{&player, exit, -direction, *target, false, std::nullopt, i};
        }
    return std::nullopt;
}
}

// Outside the box of the body they left (or in another dimension), players may enter it again.
static void openAgain(Player& player, double tick) {
    const auto it = departed.find(player.getOrCreateUniqueID().rawID);
    if (it == departed.end() || pending.contains(it->first)) return;
    const auto* system = systemInDimension(player.getDimensionId(), "");
    const auto& at = player.getPosition();
    const auto body = it->second.body;
    if (int(player.getDimensionId()) != it->second.dimension || !system || body >= system->bodies.size() ||
        !insideBox({at.x, at.y, at.z}, bodyCenter(*system, body, tick), bodyRotation(*system, body, tick), system->bodies[body].edge * boxScale / 2))
        departed.erase(it);
}

void updateLanding(Level& level, std::uint64_t tick) {
    std::vector<Move> moves;
    level.forEachPlayer([&](Player& player) {
        const auto id = player.getOrCreateUniqueID().rawID;
        if (const auto it = pending.find(id); it != pending.end()) {
            if (int(player.getDimensionId()) == it->second.target) {
                if (it->second.ship) {
                    boarding[id] = {.since = tick, .ship = *it->second.ship, .entity = {}};
                } else if (it->second.landing && !player.isCreative() && !player.isSpectator()) {
                    player.addEffect(MobEffectInstance(uint(MobEffectIds::SlowFalling), EffectDuration{arrivalFallTicks}));
                    falling[id] = {tick};
                }
                pending.erase(it);
            } else if (tick - it->second.since < transferTimeout) {
                return true;
            } else {
                pending.erase(it);
            }
        }
        if (const auto it = boarding.find(id); it != boarding.end()) {
            auto& wait = it->second;
            auto& ship = wait.ship;
            if (wait.entity) {
                const auto seat = seatOf(player, *wait.entity);
                wait.seated = seat == Seat::Taken ? wait.seated + 1 : 0;
                holdShip(*wait.entity, seat != Seat::Taken);
                if ((seat == Seat::Out || seat == Seat::Unseen) && tick - wait.asked >= 12) {
                    seatAgain(player, *wait.entity);
                    wait.asked = tick, ++wait.tries;
                }
                const bool over = seat == Seat::Gone || tick - wait.made > boardingTimeout;
                if (wait.seated >= firmlySeated || over) {
                    auto& logger = ll::mod::NativeMod::current()->getLogger();
                    if (over) logger.warn("{} could not be seated in their ship after {} tries", player.getRealName(), wait.tries);
                    else logger.info("{} is back in their ship after {} ticks and {} tries", player.getRealName(), tick - wait.since, wait.tries);
                    holdShip(*wait.entity, false);
                    if (seat == Seat::Gone) returnShip(player);
                    boarding.erase(it);
                }
                return true;
            }
            // Sent off too early, the client forgets the ride when its loading screen ends.
            if (player.isLoading() && tick - wait.since < loadingTimeout) return true;
            if (ship.system) {
                const auto toSun = sunDirection(*ship.system, ship.body, double(tick));
                ship.position = bodyCenter(*ship.system, ship.body, double(tick)) + toSun * spaceReach(*ship.system, ship.body, double(tick), ship.height);
                ship.align = flight::spaceAlignment(toSun);
            }
            if (const auto made = boardNewShip(player, {ship.position, ship.align, ship.system != nullptr})) {
                wait.entity = made, wait.made = wait.asked = tick;
            } else if (tick - wait.since > boardingTimeout) {
                returnShip(player);
                boarding.erase(it);
            }
            return true;
        }
        if (const auto it = falling.find(id); it != falling.end() && tick - it->second.since > 20 && player.isOnGround()) {
            player.removeEffect(int(MobEffectIds::SlowFalling));
            falling.erase(it);
        }
        openAgain(player, double(tick));
        auto* vehicle = player.getVehicle();
        if (vehicle && !isShip(*vehicle)) return true;
        const auto seed = level.getLevelSeed64().mValue;
        if (auto move = vehicle ? plannedShip(player, *vehicle, double(tick), seed) : planned(player, double(tick), seed)) moves.push_back(*move);
        return true;
    });
    auto& logger = ll::mod::NativeMod::current()->getLogger();
    constexpr double degrees = 180 / std::numbers::pi;
    for (const auto& move : moves) {
        const float pitch = float(-std::asin(std::clamp(move.look.y, -1.0, 1.0)) * degrees);
        const float yaw = float(std::atan2(-move.look.x, move.look.z) * degrees);
        pending[move.player->getOrCreateUniqueID().rawID] = {move.dimension, tick, move.landing, move.ship};
        const auto id = move.player->getOrCreateUniqueID().rawID;
        if (move.landing) departed.erase(id);
        else departed[id] = {move.dimension, move.body};
        // Bedrock can't move an entity with its rider between dimensions: the ship is left out
        // here and a new one waits under the pilot on arrival.
        if (move.ship)
            if (auto* ship = move.player->getVehicle()) stowShip(*move.player, *ship);
        logFlight(std::format("E,{} dimension {} {} a ship", move.landing ? "lands in" : "returns to space in", move.dimension, move.ship ? "with" : "without"));
        logger.info("{} {} dimension {} at {:.0f} {:.0f} {:.0f}", move.player->getRealName(), move.landing ? "lands in" : "returns to space in",
                    move.dimension, move.position.x, move.position.y, move.position.z);
        move.player->teleport(Vec3(float(move.position.x), float(move.position.y), float(move.position.z)), DimensionType(move.dimension),
                              Vec2(pitch, yaw));
    }
}

void clearLanding() {
    pending.clear();
    falling.clear();
    boarding.clear();
    departed.clear();
}
}
