#include "integration/minecraft/SpaceDimension.h"

#include "ll/api/mod/NativeMod.h"
#include "more_dimensions/api/dimension/CustomDimensionManager.h"

#include <exception>
#include <map>
#include <mutex>
#include <string>

namespace cosmos {
namespace {
std::mutex mutex;
std::map<std::string, int, std::less<>> ids;
}

void registerSystemDimensions() {
    auto& logger = ll::mod::NativeMod::current()->getLogger();
    for (const auto& system : universe().systems) {
        try {
            // Void generator: no terrain, so the scene is the only thing in view. MoreDimensions
            // persists each dimension per world and reuses its id on later loads.
            const int id = more_dimensions::CustomDimensionManager::getInstance().addSimpleDimension(system.dimension, 2026, GeneratorType::Void);
            {
                std::scoped_lock lock(mutex);
                ids[system.dimension] = id;
            }
            logger.info("Registered dimension {} ({}) with id {}", system.dimension, system.name, id);
        } catch (const std::exception& error) {
            logger.error("Could not register {}: {}", system.dimension, error.what());
        }
    }
}

std::optional<int> systemDimensionId(std::string_view dimension) {
    std::scoped_lock lock(mutex);
    const auto it = ids.find(dimension);
    if (it == ids.end()) return std::nullopt;
    return it->second;
}

StarSystem const* systemInDimension(int id, std::string_view name) {
    if (const auto* byName = universe().byDimension(name)) return byName;
    std::scoped_lock lock(mutex);
    for (const auto& [dimension, registered] : ids)
        if (registered == id) return universe().byDimension(dimension);
    return nullptr;
}

void clearSystemDimensions() {
    std::scoped_lock lock(mutex);
    ids.clear();
}
}
