#include "integration/minecraft/SpaceCommands.h"
#include "integration/minecraft/SolarClock.h"

#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "ll/api/mod/NativeMod.h"
#include "mc/network/packet/UpdateAbilitiesPacket.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/world/actor/player/AbilitiesIndex.h"
#include "mc/world/actor/player/LayeredAbilities.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/Tick.h"
#include "integration/minecraft/SpaceDimension.h"
#include "integration/minecraft/Weather.h"
#include "integration/minecraft/Auroras.h"
#include "integration/minecraft/Storms.h"
#include "ll/api/command/SoftEnum.h"
#include "universe/Universe.h"

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <numbers>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <string>
#include <vector>

namespace cosmos {
// Command parameters need external linkage: LeviLamina reflects them with boost::pfr.
struct SpeedParams {
    float multiplier;
};

// Every body of every star system, filled at registration from the universe data.
enum class CosmosBody {};
struct PlanetParams {
    ll::command::SoftEnum<CosmosBody> body;
};

namespace {
// Vanilla Bedrock defaults for the base ability layer.
constexpr float defaultFlySpeed = 0.05f;
constexpr float defaultVerticalFlySpeed = 1.0f;
constexpr float defaultWalkSpeed = 0.1f;
// The client only moves the player through loaded chunks. Far above this, one tick's movement
// lands beyond them and the player stops dead (seen at 20000x), so long trips use /planet.
constexpr float maxMultiplier = 1000.0f;

void applySpeed(Player& player, float multiplier, CommandOutput& output) {
    auto& abilities = player.getAbilities();
    const bool ok = abilities.setAbility(AbilitiesIndex::FlySpeed, defaultFlySpeed * multiplier) &&
                    abilities.setAbility(AbilitiesIndex::VerticalFlySpeed, defaultVerticalFlySpeed * multiplier) &&
                    abilities.setAbility(AbilitiesIndex::WalkSpeed, defaultWalkSpeed * std::min(multiplier, 10.0f));
    if (!ok) {
        output.error("Could not change movement abilities");
        return;
    }
    // Movement is predicted on the client, so it needs the new abilities too.
    UpdateAbilitiesPacket{player.getOrCreateUniqueID(), abilities}.sendTo(player);
    output.success(std::format("Space speed set to {}x (flying about {:.0f} blocks/s, double while sprinting)",
                               multiplier, 11.0f * multiplier));
}

Player* commandPlayer(CommandOrigin const& origin, CommandOutput& output, std::string_view command) {
    auto* entity = origin.getEntity();
    if (!entity || !entity->isPlayer()) {
        output.error(std::format("Run /{} as a player", command));
        return nullptr;
    }
    return static_cast<Player*>(entity);
}

struct Destination {
    StarSystem const* system;
    std::size_t body;
};

// Command names: the body's id, or <system>_<id> when two systems share an id.
std::vector<std::pair<std::string, Destination>> destinations() {
    std::vector<std::pair<std::string, Destination>> result;
    std::map<std::string, int> uses;
    for (const auto& system : universe().systems)
        for (const auto& body : system.bodies) ++uses[body.id];
    for (const auto& system : universe().systems)
        for (std::size_t i = 0; i < system.bodies.size(); ++i)
            result.push_back({uses[system.bodies[i].id] > 1 ? system.id + "_" + system.bodies[i].id : system.bodies[i].id, {&system, i}});
    return result;
}

// A spot from which the whole body shows, looking at its center: planets from their sunlit side
// (a little around from the light and slightly above), stars from outside their glow, black
// holes from above their disc.
void travel(Player& player, std::string const& name, CommandOutput& output) {
    const auto all = destinations();
    const auto found = std::find_if(all.begin(), all.end(), [&](auto const& entry) { return entry.first == name; });
    if (found == all.end()) {
        output.error(std::format("Unknown body {}", name));
        return;
    }
    const auto& system = *found->second.system;
    const std::size_t index = found->second.body;
    const auto& body = system.bodies[index];
    const auto dimension = systemDimensionId(system.dimension);
    if (!dimension) {
        output.error(std::format("{} is not registered in this world (see the log)", system.dimension));
        return;
    }
    // Bodies move: aim at where it is on this tick.
    const auto tick = serverTick().value_or(player.getLevel().getCurrentTick().tickID);
    const auto center = bodyCenter(system, index, double(tick));
    glm::dvec3 direction;
    double distance;
    if (body.kind == BodyKind::Star) {
        direction = glm::normalize(glm::dvec3(0.2, 0.12, 1));
        distance = body.edge * 4;
    } else if (body.kind == BodyKind::BlackHole) {
        direction = glm::normalize(bodyRotation(system, index, 0) * glm::dvec3(0, 0.45, 1));
        distance = body.edge;
    } else {
        glm::dvec3 out = lightCenter(system, index, double(tick)) - center;
        out.y = 0;
        out = glm::length(out) > 1e-6 ? glm::normalize(out) : glm::dvec3(0, 0, 1);
        const auto around = glm::dmat3(glm::rotate(glm::dmat4(1), glm::radians(30.0), glm::dvec3(0, 1, 0)));
        direction = glm::normalize(around * out + glm::dvec3(0, 0.12, 0));
        distance = body.edge * 3;
    }
    const auto position = center + direction * distance;
    const auto look = -direction;
    constexpr double degrees = 180 / std::numbers::pi;
    const float pitch = float(-std::asin(look.y) * degrees), yaw = float(std::atan2(-look.x, look.z) * degrees);
    player.teleport(Vec3(float(position.x), float(position.y), float(position.z)), DimensionType(*dimension), Vec2(pitch, yaw));
    output.success(std::format("Travelled to {} in {} ({:.0f} {:.0f} {:.0f}) at tick {}", body.name, system.name, position.x, position.y,
                               position.z, tick));
}
}

void registerSpaceCommands() {
    auto& command = ll::command::CommandRegistrar::getServerInstance().getOrCreateCommand(
        "spacespeed", "Multiply flying speed for travelling through space (1 = normal)",
        CommandPermissionLevel::GameDirectors);
    command.overload<SpeedParams>().required("multiplier").execute(
        [](CommandOrigin const& origin, CommandOutput& output, SpeedParams const& params) {
            auto* player = commandPlayer(origin, output, "spacespeed");
            if (!player) return;
            if (!(params.multiplier > 0) || !std::isfinite(params.multiplier)) {
                output.error("The multiplier must be a number greater than 0");
                return;
            }
            if (params.multiplier > maxMultiplier)
                output.success(std::format("Capped at {}x: faster than that, the game stops you at unloaded chunks. Use /planet <name> for long trips.", maxMultiplier));
            applySpeed(*player, std::min(params.multiplier, maxMultiplier), output);
        });
    command.overload().text("reset").execute([](CommandOrigin const& origin, CommandOutput& output) {
        if (auto* player = commandPlayer(origin, output, "spacespeed")) applySpeed(*player, 1.0f, output);
    });

    // /meteors shower|crash|clear (Cosmic Horizons: /cosmos weather).
    auto& meteors = ll::command::CommandRegistrar::getServerInstance().getOrCreateCommand(
        "meteors", "Start a meteor shower or crash where you stand, or clear them", CommandPermissionLevel::GameDirectors);
    for (const auto* kind : {"shower", "crash"}) {
        const bool heavy = std::string_view(kind) == "crash";
        meteors.overload().text(kind).execute([heavy](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = commandPlayer(origin, output, "meteors");
            if (!player) return;
            if (startMeteors(*player, heavy)) output.success(heavy ? "Meteors incoming: a crash" : "Meteors incoming: a shower");
            else output.error("No meteors fall here (try the Moon or Mars)");
        });
    }
    meteors.overload().text("clear").execute([](CommandOrigin const&, CommandOutput& output) {
        clearWeather();
        output.success("Cleared all meteors");
    });

    // /storm twister|tornado|thunder|clear (Cosmic Horizons: /cosmos weather storm).
    auto& stormCommand = ll::command::CommandRegistrar::getServerInstance().getOrCreateCommand(
        "storm", "Start a storm near you, or clear the storms here", CommandPermissionLevel::GameDirectors);
    for (const auto& [name, kind] : {std::pair{"twister", storm::Kind::Twister}, std::pair{"tornado", storm::Kind::Tornado},
                                     std::pair{"thunder", storm::Kind::Thunder}}) {
        stormCommand.overload().text(name).execute([kind, name](CommandOrigin const& origin, CommandOutput& output) {
            auto* player = commandPlayer(origin, output, "storm");
            if (!player) return;
            if (startStorm(*player, kind)) output.success(std::string("A ") + name + " is forming nearby");
            else output.error("No storms here, or no loaded ground for one (try Mars)");
        });
    }
    stormCommand.overload().text("clear").execute([](CommandOrigin const& origin, CommandOutput& output) {
        auto* player = commandPlayer(origin, output, "storm");
        if (!player) return;
        output.success("Cleared " + std::to_string(stopStorms(*player)) + " storms");
    });

    // /aurora show|auto: Cosmic Horizons shows it every third night over listed biomes only.
    auto& auroraCommand = ll::command::CommandRegistrar::getServerInstance().getOrCreateCommand(
        "aurora", "Show the aurora every night, or only as Cosmic Horizons does", CommandPermissionLevel::GameDirectors);
    auroraCommand.overload().text("show").execute([](CommandOrigin const&, CommandOutput& output) {
        setAuroraAlways(true);
        output.success("The aurora shows every night on Earth and Mars, in any biome");
    });
    auroraCommand.overload().text("auto").execute([](CommandOrigin const&, CommandOutput& output) {
        setAuroraAlways(false);
        output.success("The aurora shows every third night over cold biomes (Earth) and the polar flats (Mars)");
    });

    auto& registrar = ll::command::CommandRegistrar::getServerInstance();
    std::vector<std::string> names;
    for (const auto& [name, destination] : destinations()) names.push_back(name);
    const std::string enumName(ll::command::enum_name_v<ll::command::SoftEnum<CosmosBody>>);
    if (!registrar.tryRegisterSoftEnum(enumName, names)) registrar.setSoftEnumValues(enumName, names);
    auto& planet = registrar.getOrCreateCommand("planet", "Teleport to a star, planet, moon or black hole of any star system",
                                                CommandPermissionLevel::GameDirectors);
    planet.overload<PlanetParams>().required("body").execute(
        [](CommandOrigin const& origin, CommandOutput& output, PlanetParams const& params) {
            if (auto* player = commandPlayer(origin, output, "planet")) travel(*player, params.body, output);
        });
}
}
