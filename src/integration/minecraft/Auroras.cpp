#include "integration/minecraft/Auroras.h"
#include "integration/minecraft/PlanetDimension.h"
#include "weather/Aurora.h"

#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/deps/core/math/Vec3.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/BlockPos.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/LevelSeed64.h"
#include "mc/world/level/biome/Biome.h"
#include "mc/world/level/dimension/Dimension.h"

#include <atomic>
#include <cmath>
#include <string_view>
#include <vector>

namespace cosmos {
namespace {
std::atomic<bool> inside{false}, always{false};

bool has(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

// Java biome tags the aurora data names, for a Bedrock biome: cold ones (base temperature at
// most a taiga's, or named so) and taigas.
std::vector<std::string> tagsOf(Biome const& biome, std::string const& name) {
    std::vector<std::string> tags;
    const float temperature = biome.mTemperature;
    if (temperature <= 0.25f || has(name, "cold") || has(name, "frozen") || has(name, "ice") || has(name, "snow") || has(name, "taiga")) {
        tags.push_back("c:is_cold");
        tags.push_back("forge:is_cold");
    }
    if (has(name, "taiga")) tags.push_back("minecraft:is_taiga");
    return tags;
}

bool underAurora(Level& level, Player& player) {
    auto& dimension = player.getDimension();
    const auto key = dimensionKey(int(player.getDimensionId()), *dimension.mName);
    const auto* aurora = auroraOf(key);
    if (!aurora) return false;
    if (aurora->biomes.empty()) return true;
    const auto& at = player.getPosition();
    const BlockPos pos(int(std::floor(at.x)), int(std::floor(at.y)), int(std::floor(at.z)));
    // Cosmic Horizons' own planets: their terrain's biome, as Cosmic Horizons generates it.
    if (auto biome = planetBiome(key, level.getLevelSeed64().mValue, pos.x, pos.y, pos.z); !biome.empty())
        return aurora::inBiomes(aurora->biomes, biome, {});
    const auto& biome = player.getDimensionBlockSource().getBiome(pos);
    auto name = biome.mHash->getString();
    if (name.find(':') == std::string::npos) name = "minecraft:" + name;
    return aurora::inBiomes(aurora->biomes, name, tagsOf(biome, name));
}
}

void updateAuroras(Level& level, std::uint64_t tick) {
    if (tick % 10 != 0) return;
    auto client = ll::service::getClientInstance();
    auto* local = client ? client->getLocalPlayer() : nullptr;
    if (!local) {
        inside = false;
        return;
    }
    const auto id = local->getOrCreateUniqueID();
    bool found = false, here = false;
    level.forEachPlayer([&](Player& player) {
        if (player.getOrCreateUniqueID() != id) return true;
        found = true;
        here = underAurora(level, player);
        return false;
    });
    inside = found && here;
}

void clearAuroras() {
    inside = false;
    always = false;
}

bool auroraBiomeHere() { return inside; }
void setAuroraAlways(bool value) { always = value; }
bool auroraAlways() { return always; }

AuroraWeather const* auroraOf(std::string const& dimension) {
    for (const auto& system : universe().systems)
        for (const auto& body : system.bodies)
            if (body.landing && body.landing->dimension == dimension && body.aurora) return &*body.aurora;
    return nullptr;
}
}
