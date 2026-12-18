#include "integration/renderdragon/MaterialOverride.h"
#include "integration/renderdragon/FileRedirect.h"
#include "rendering/shaders/ShaderPatch.h"

#include "ll/api/mod/NativeMod.h"

#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace cosmos {
namespace {
namespace fs = std::filesystem;

// Immediate meshes, which is how we draw, go through the first. The second draws the game's own
// particles with the same legacy materials.
constexpr std::array materials{"MeshFallbackPosUVNormalColor.material.bin", "Particle.material.bin"};
Redirect* meshMaterial{};

fs::path guardFile;                // Present while the patched shaders are on trial.
std::atomic<bool> worldTrial{};    // Materials loaded, no world drawn yet.
int worldFrames{};                 // Render thread only, like the next.
std::array<int, 5> shaderFrames{}; // Per ShaderUse: frames drawn so far.
constexpr int trialFrames = 60;

constexpr auto instead = "the processor draws the black hole, and clouds and rings are simpler";

auto& logger() { return ll::mod::NativeMod::current()->getLogger(); }

void setGuard(char const* stage) {
    std::ofstream(guardFile, std::ios::trunc) << stage;
}
void clearGuard() {
    std::error_code ignored;
    fs::remove(guardFile, ignored);
}

std::vector<std::uint8_t> readFile(fs::path const& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}
}

void installMaterialOverride() {
    const auto& mod = *ll::mod::NativeMod::current();
    const auto replacements = shaders::readReplacements(readFile(mod.getModDir() / "cosmos" / "shaders" / "space.bin"));
    if (replacements.shaders.empty()) {
        logger().warn("Space shaders missing; {}", instead);
        return;
    }
    std::error_code error;
    const auto cache = mod.getDataDir() / "shaders";
    fs::create_directories(cache, error);
    guardFile = cache / "trial";
    if (fs::exists(guardFile, error)) {
        logger().warn("The game stopped while trying the space shaders, so they stay off: {}. Delete {} to try again", instead, guardFile.string());
        return;
    }

    const auto source = gameDataFolder() / "renderer" / "materials";
    for (const auto* file : materials) {
        const auto result = shaders::patchMaterial(readFile(source / file), replacements);
        if (!result.replaced) {
            logger().warn("This game version's shaders are not the ones ours were made for; {}", instead);
            return;
        }
        std::ofstream out(cache / file, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<char const*>(result.material.data()), std::streamsize(result.material.size()));
        out.close();
        if (!out) {
            logger().warn("Could not write {}; {}", (cache / file).string(), instead);
            return;
        }
    }
    for (const auto* file : materials) {
        auto& redirect = redirectFile((fs::path("renderer/materials/") += file).wstring(), cache / file);
        if (!meshMaterial) meshMaterial = &redirect;
    }
    worldTrial = true;
    setGuard("world");
    logger().info("Space shaders ready for the game to load");
}

bool shadersLoaded() { return meshMaterial && meshMaterial->served; }

void noteWorldFrame() {
    if (!worldTrial || ++worldFrames < trialFrames) return;
    worldTrial = false;
    clearGuard();
    if (shadersLoaded()) logger().info("Space shaders loaded by the game");
    else logger().info("Space shaders not loaded by the game; {}", instead);
}

void noteShaderFrame(ShaderUse use) {
    auto& frames = shaderFrames[std::size_t(use)];
    if (frames > trialFrames) return;
    if (frames++ == 0) setGuard("space shaders");
    if (frames > trialFrames) clearGuard();
}

void noteShutdown() {
    if (guardFile.empty()) return;
    bool trying = worldTrial;
    for (const int frames : shaderFrames) trying |= frames > 0 && frames <= trialFrames;
    if (trying) clearGuard();
}
}
