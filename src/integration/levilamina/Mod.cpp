#include "integration/minecraft/Auroras.h"
#include "integration/minecraft/Flags.h"
#include "integration/minecraft/Gameplay.h"
#include "integration/minecraft/Landing.h"
#include "integration/minecraft/PlanetDimension.h"
#include "integration/minecraft/Ship.h"
#include "integration/minecraft/Storms.h"
#include "integration/minecraft/SolarClock.h"
#include "integration/minecraft/SpaceCommands.h"
#include "integration/minecraft/SpaceDimension.h"
#include "integration/minecraft/Weather.h"
#include "integration/renderdragon/FileRedirect.h"
#include "integration/renderdragon/MaterialOverride.h"
#include "integration/renderdragon/SpaceScene.h"
#include "ll/api/Versions.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/command/ServerCommandRegisterEvent.h"
#include "ll/api/event/input/KeyInputEvent.h"
#include "ll/api/event/server/ServerStartedEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/event/world/SpawnMobEvent.h"
#include "mc/world/level/BlockSource.h"
#include "mc/world/level/Tick.h"
#include "ll/api/mod/RegisterHelper.h"
#include "universe/Universe.h"

namespace cosmos {
class Mod {
    ll::event::ListenerPtr key;
    ll::event::ListenerPtr exitLevel;
    ll::event::ListenerPtr serverStarted;
    ll::event::ListenerPtr commands;
    ll::event::ListenerPtr serverTicks;
    ll::event::ListenerPtr spawns;
    bool installed{};

    static bool detach(ll::event::ListenerPtr& listener) {
        auto& bus = ll::event::EventBus::getInstance();
        if (listener && !bus.removeListener(listener) && bus.hasListener(listener)) return false;
        listener.reset();
        return true;
    }

public:
    static Mod& instance() {
        static Mod mod;
        return mod;
    }
    bool load() {
        const auto version = ll::getLoaderVersion();
        auto& logger = ll::mod::NativeMod::current()->getLogger();
        logger.info("Cosmic Horizons Bedrock: a port of Cosmic Horizons by GHO__ST, used with permission. "
                    "Licensed CC BY-NC-SA 4.0.");
        // Every 26.60.x from 13 on targets the same game build (1.26.60.5). Another minor version
        // means another game build, where the render hooks may not fit.
        if (version.major != 26 || version.minor != 60 || version.patch < 13) {
            logger.error("This build requires LeviLamina 26.60.13 or a later 26.60 release, found {}", version.to_string());
            return false;
        }
        // The Cosmic Horizons universe data ships in <mod>/cosmos/universe.
        setUniverseRoot(ll::mod::NativeMod::current()->getModDir() / "cosmos" / "universe");
        const auto& loaded = universe();
        for (const auto& problem : loaded.problems) logger.warn("Universe data: {}", problem);
        std::size_t bodies = 0;
        for (const auto& system : loaded.systems) bodies += system.bodies.size();
        logger.info("Loaded {} star systems with {} bodies", loaded.systems.size(), bodies);
        if (loaded.systems.empty()) return false;
        // The game opens its materials once, soon after the mods load.
        installMaterialOverride();
        if (!installRedirects())
            logger.warn("Could not reach the game's file functions: the processor draws the black hole");
        return true;
    }
    bool enable() {
        if ((installed || key || exitLevel || serverStarted || commands || serverTicks || spawns) && !disable()) return false;
        const auto session = resetSpaceSession();
        auto& bus = ll::event::EventBus::getInstance();
        installed = installWorldPass();
        if (!installed) {
            ll::mod::NativeMod::current()->getLogger().error("Failed to attach the 1.26.60.5 player render pass");
            return false;
        }
        installGameplay();
        installShips();
        installFlags();
        try {
            key = bus.emplaceListener<ll::event::KeyInputEvent>([session](ll::event::KeyInputEvent& event) {
                constexpr int f8 = 0x77;
                if (event.keyCode() == f8 && !event.isDown()) toggleSpace(session);
            });
            exitLevel = bus.emplaceListener<ll::event::ClientExitLevelEvent>([session](auto&) {
                leaveWorld(session);
                clearServerTick();
                clearSystemDimensions();
                clearPlanetDimensions();
                clearLanding();
                clearWeather();
                clearShips();
                clearStorms();
                clearAuroras();
                clearFlags();
            });
            serverTicks = bus.emplaceListener<ll::event::ServerLevelTickEvent>(
                [](ll::event::ServerLevelTickEvent& event) {
                    const auto tick = event.level().getCurrentTick().tickID;
                    publishServerTick(tick);
                    updateLanding(event.level(), tick);
                    updateItems(event.level());
                    updateSurvival(event.level(), tick);
                    updateThrown(event.level(), tick);
                    updateShips(event.level(), tick);
                    updateWeather(event.level(), tick);
                    updateStorms(event.level(), tick);
                    updateAuroras(event.level(), tick);
                    updateFlags(event.level(), tick);
                });
            // Cosmic Horizons has no mobs: its Moon, Mars and space biomes list no spawners, so
            // nothing spawns there on its own.
            spawns = bus.emplaceListener<ll::event::SpawningMobEvent>([](ll::event::SpawningMobEvent& event) {
                const int dimension = event.blockSource().getDimensionId();
                if (dimension != 0 && event.naturalSpawn() && !planetDimensionName(dimension).empty()) event.cancel();
            });
            // The integrated server of each local world registers one dimension per star system once it is running.
            serverStarted = bus.emplaceListener<ll::event::ServerStartedEvent>([](auto&) {
                registerSystemDimensions();
                registerPlanetDimensions();
            });
            // Low priority: LeviLamina clears and rebuilds the server registry at Normal priority first.
            commands = bus.emplaceListener<ll::event::command::ServerCommandRegisterEvent>(
                [](auto&) { registerSpaceCommands(); }, ll::event::EventPriority::Low);
            if (key && exitLevel && serverStarted && commands && serverTicks && spawns) return true;
        } catch (...) {
            disable();
            throw;
        }
        ll::mod::NativeMod::current()->getLogger().error("Could not register input, world-exit, server-start, server-tick, spawn and command listeners");
        disable();
        return false;
    }
    bool disable() {
        resetSpaceSession();
        noteShutdown();
        const bool keyDetached = detach(key);
        const bool exitDetached = detach(exitLevel);
        const bool serverDetached = detach(serverStarted);
        const bool commandsDetached = detach(commands);
        const bool ticksDetached = detach(serverTicks);
        const bool spawnsDetached = detach(spawns);
        clearServerTick();
        clearLanding();
        clearWeather();
        removeGameplay();
        removeShips();
        removeFlags();
        clearStorms();
        clearAuroras();
        if (installed && !removeWorldPass()) return false;
        installed = false;
        return keyDetached && exitDetached && serverDetached && commandsDetached && ticksDetached && spawnsDetached;
    }
};
}

LL_REGISTER_MOD(cosmos::Mod, cosmos::Mod::instance());
