#include "integration/renderdragon/SpaceScene.h"
#include "integration/renderdragon/MaterialOverride.h"
#include "integration/renderdragon/ShipView.h"
#include "flight/ShipModel.h"
#include "integration/minecraft/SolarClock.h"
#include "rendering/meshes/SpaceMeshes.h"
#include "rendering/textures/CloudTexture.h"
#include "rendering/textures/HoleTexture.h"
#include "rendering/textures/PlanetAtlas.h"
#include "rendering/textures/RingTexture.h"
#include "rendering/textures/SurfaceDetail.h"
#include "integration/minecraft/SpaceDimension.h"
#include "integration/minecraft/Auroras.h"
#include "integration/minecraft/PlanetDimension.h"
#include "integration/minecraft/Storms.h"
#include "integration/minecraft/Weather.h"
#include "weather/Aurora.h"
#include "weather/Meteor.h"
#include "weather/Storm.h"
#include "weather/Tornado.h"
#include "universe/Universe.h"

#include "ll/api/memory/Hook.h"
#include "ll/api/mod/NativeMod.h"
#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/renderer/BaseActorRenderContext.h"
#include "mc/client/renderer/RenderMaterialGroup.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/client/renderer/TextureGroup.h"
#include "mc/client/renderer/game/LevelRendererCamera.h"
#include "mc/client/renderer/game/LevelRendererPlayer.h"
#include "mc/deps/core/math/Color.h"
#include "mc/deps/minecraft_renderer/objects/SkyRenderObject.h"
#include "mc/deps/minecraft_renderer/objects/ViewRenderData.h"
#include "mc/deps/minecraft_renderer/objects/ViewRenderObject.h"
#include "mc/deps/minecraft_renderer/resources/OffscreenCaptureDescription.h"
#include "mc/world/level/Level.h"
#include "mc/common/client/renderer/helpers/MeshHelpers.h"
#include "mc/deps/core/container/Blob.h"
#include "mc/deps/core/file/PathView.h"
#include "mc/deps/core/image/Image.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/core_graphics/ImageBuffer.h"
#include "mc/deps/minecraft_renderer/renderer/BedrockTextureData.h"
#include "mc/deps/minecraft_renderer/renderer/MaterialPtr.h"
#include "mc/deps/minecraft_renderer/renderer/TexturePtr.h"
#include "mc/deps/minecraft_renderer/resources/ServerTexture.h"
#include "mc/deps/renderer/Camera.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/world/actor/Actor.h"
#include "mc/world/level/dimension/Dimension.h"
#include "mc/world/level/dimension/DimensionType.h"
#include "mc/world/level/ILevel.h"
#include "mc/world/level/Tick.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <glm/geometric.hpp>
#include <glm/matrix.hpp>
#include <glm/trigonometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <chrono>
#include <exception>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>

namespace cosmos {
static void forgetAurora(); // See the auroras below.
namespace {
std::mutex stateMutex;
std::uint64_t currentSession{};
bool visible{true};
bool submitted{};
std::filesystem::path textureRoot;
SpaceFrame frame;

auto& logger() { return ll::mod::NativeMod::current()->getLogger(); }

// One atlas per star system, generated off-thread the first time it is needed and uploaded once
// per texture group.
struct SystemArt {
    std::shared_future<atlas::GeneratedAtlas> pixels;
    std::unique_ptr<ResourceLocation> location;
    mce::TextureGroup* uploadedTo{};
    bool reportedMissing{};
    bool reportedProblems{};
};
std::map<std::string, SystemArt> arts;

// What the black hole shader reads: the sky and the hole's numbers. Uploaded again only if they change.
struct HoleShader {
    std::unique_ptr<ResourceLocation> location;
    mce::TextureGroup* uploadedTo{};
    std::vector<float> constants;
    bool reported{};
};
HoleShader holeShader;

// What the cloud and ring shaders read. A planet's cloud field is baked once on worker threads; a
// ring's texture is small and goes up again whenever its light has moved.
struct CloudShader {
    std::shared_future<ShaderTexture> baked;
    std::unique_ptr<ResourceLocation> location;
    mce::TextureGroup* uploadedTo{};
};
std::map<std::string, CloudShader> cloudShaders; // By system and body.
struct RingShader {
    std::unique_ptr<ResourceLocation> location;
    mce::TextureGroup* uploadedTo{};
    std::vector<float> numbers;
};
std::map<std::string, RingShader> ringShaders; // By system, body and ring.

// The ray-traced black hole when the shader is not available. Each trace runs on worker threads while the game draws; the newest
// finished image is uploaded and shown. Images stay fixed to world directions, so one that is a
// frame or two old still lines up as the camera turns.
struct HoleTexture {
    std::unique_ptr<ResourceLocation> location;
    mce::TextureGroup* uploadedTo{};
    bool reported{};
    std::future<hole::Image> pending;
    hole::Image current;
    bool fresh{};
    std::chrono::steady_clock::time_point started;
    std::chrono::steady_clock::duration took{}; // How long the last trace ran.
    glm::dvec3 lastCamera{}, lastForward{};
};
HoleTexture holeTexture;
mce::TextureGroup* auroraTextureAt{}; // Where the aurora ray texture was uploaded.
mce::TextureGroup* meteorTexturesAt{}; // Where the meteor atlas, white and magma textures were uploaded.

// Full-resolution textures for the nearest planets (SurfaceDetail). Maps load once per planet;
// shading runs on worker threads and the newest finished texture is shown.
using Pixels = std::shared_ptr<const std::vector<std::uint8_t>>;
struct DetailSlot {
    std::string system;
    std::size_t body{};
    std::unique_ptr<ResourceLocation> location;
    std::shared_future<std::shared_ptr<const detail::Maps>> maps;
    std::future<Pixels> pending;
    Pixels current;
    bool fresh{}, reported{}, failed{};
    mce::TextureGroup* uploadedTo{};
    std::chrono::steady_clock::time_point started, wanted;
    glm::dvec3 lastLight{}, lastCamera{};
};
std::vector<std::unique_ptr<DetailSlot>> details;
// Work belonging to dropped slots, kept until it finishes (an async future blocks when destroyed).
std::vector<std::future<Pixels>> retiredShades;
std::vector<std::shared_future<std::shared_ptr<const detail::Maps>>> retiredMaps;

void forgetStorms(); // See the storms below.
void forgetShips();

void resetWorld() {
    visible = true;
    submitted = false;
    for (auto& [id, art] : arts) art.uploadedTo = nullptr, art.reportedMissing = false;
    holeTexture.uploadedTo = nullptr;
    holeTexture.current.visible = false;
    forgetStorms();
    forgetShips();
    auroraTextureAt = nullptr;
    forgetAurora();
    meteorTexturesAt = nullptr;
    holeShader.uploadedTo = nullptr;
    for (auto& [id, cloud] : cloudShaders) cloud.uploadedTo = nullptr;
    for (auto& [id, ring] : ringShaders) ring.uploadedTo = nullptr;
    for (auto& slot : details) slot->uploadedTo = nullptr;
}

template <class Future>
bool ready(Future const& future) {
    return future.valid() && future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

void retire(DetailSlot& slot, mce::TextureGroup* textures) {
    if (slot.pending.valid()) retiredShades.push_back(std::move(slot.pending));
    if (slot.maps.valid()) retiredMaps.push_back(std::move(slot.maps));
    if (textures && slot.uploadedTo == textures && slot.location) textures->unloadTexture(*slot.location, false);
}

// Collects finished shading, uploads it, and returns the planets whose texture can be drawn.
std::vector<std::pair<std::size_t, mce::TexturePtr>> readyDetails(StarSystem const& system, mce::TextureGroup& textures) {
    std::vector<std::pair<std::size_t, mce::TexturePtr>> result;
    for (auto& slot : details) {
        if (slot->system != system.id) continue;
        if (ready(slot->pending)) {
            slot->current = slot->pending.get();
            slot->fresh = true;
        }
        if (!slot->current) continue;
        if (slot->fresh || slot->uploadedTo != &textures) {
            mce::Image image(detail::width, detail::height, mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
            image.setRawImage(mce::Blob(slot->current->data(), slot->current->size()));
            if (slot->uploadedTo != &textures) {
                textures.uploadTexture(*slot->location, cg::ImageBuffer(std::move(image)));
                slot->uploadedTo = &textures;
                if (!slot->reported) logger().info("Uploaded the {}x{} surface of {}", detail::width, detail::height, system.bodies[slot->body].name);
                slot->reported = true;
            } else if (!textures.updateTextureInPlace(*slot->location, cg::ImageBuffer(std::move(image)))) {
                slot->uploadedTo = nullptr;
                continue;
            }
            slot->fresh = false;
        }
        auto texture = textures.getTexture(*slot->location, false, std::nullopt, cg::TextureSetLayerType::Color);
        if (!texture.mClientTexture || texture.mClientTexture->mIsMissingTexture == IsMissingTexture::Yes) {
            slot->uploadedTo = nullptr;
            continue;
        }
        result.emplace_back(slot->body, std::move(texture));
    }
    return result;
}

// Picks the planets that get a detail texture and starts loading or shading where needed.
void advanceDetails(StarSystem const& system, std::vector<SpaceFrame::DetailCandidate> candidates, double ticks, mce::TextureGroup& textures) {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    const auto find = [&](std::size_t body) -> DetailSlot* {
        for (auto& slot : details)
            if (slot->system == system.id && slot->body == body) return slot.get();
        return nullptr;
    };
    std::sort(candidates.begin(), candidates.end(), [](auto const& a, auto const& b) { return a.apparent > b.apparent; });
    std::size_t chosen = 0;
    for (const auto& c : candidates) {
        if (chosen == maxDetails) break;
        auto* slot = find(c.body);
        if (!slot && c.apparent < detailStart) continue;
        if (slot && slot->failed) {
            slot->wanted = now; // Keep the failure so the load is not retried every few seconds.
            continue;
        }
        ++chosen;
        if (!slot) {
            auto& made = details.emplace_back(std::make_unique<DetailSlot>());
            slot = made.get();
            slot->system = system.id, slot->body = c.body;
            slot->location = std::make_unique<ResourceLocation>(Core::PathView{"cosmos/surface/" + system.id + "/" + std::to_string(c.body)}, ResourceFileSystem::Raw);
            slot->maps = std::async(std::launch::async, [&body = system.bodies[c.body], root = textureRoot] {
                             std::vector<std::string> missing;
                             return detail::load(body, root, &missing);
                         }).share();
        }
        slot->wanted = now;
        if (slot->pending.valid() || !ready(slot->maps)) continue;
        const auto maps = slot->maps.get();
        if (!maps) {
            slot->failed = true;
            logger().warn("{}: no surface texture for a close-up", system.bodies[c.body].name);
            continue;
        }
        detail::Request request;
        request.maps = maps;
        request.light = c.light, request.camera = c.camera, request.ticks = ticks;
        // The light moves with the orbit: then every face is reshaded, at most 4 times a second.
        // Flowing bands and highlights only need the faces in view, under the same light as the rest.
        const auto since = now - slot->started;
        const bool lightMoved = glm::dot(c.light, slot->lastLight) < std::cos(glm::radians(0.25)) && since >= milliseconds(250);
        const double cameraMove = glm::distance(c.camera, slot->lastCamera) / std::max(glm::length(c.camera), 1.0);
        if (!slot->current || lightMoved) {
            slot->lastLight = c.light;
        } else if ((detail::flows(*maps) && since >= milliseconds(125)) ||
                   (detail::glossy(*maps) && cameraMove > 0.002 && since >= milliseconds(100))) {
            request.faces = detail::visibleFaces(c.camera);
            request.previous = slot->current;
            request.light = slot->lastLight;
        } else {
            continue;
        }
        slot->lastCamera = c.camera;
        slot->started = now;
        slot->pending = std::async(std::launch::async, [request] { return detail::shade(request); });
    }
    // Drop slots nobody has wanted for a while, and finished leftovers.
    for (auto it = details.begin(); it != details.end();) {
        if (now - (*it)->wanted > seconds(5)) {
            retire(**it, &textures);
            it = details.erase(it);
        } else {
            ++it;
        }
    }
    std::erase_if(retiredShades, [](auto const& f) { return ready(f); });
    std::erase_if(retiredMaps, [](auto const& f) { return ready(f); });
}

// Starts the next trace when the last one is done, and returns the newest finished image.
hole::Image const* advanceHole(std::optional<hole::Request> const& request) {
    auto& h = holeTexture;
    if (!request) {
        h.current.visible = false;
        return nullptr;
    }
    if (h.pending.valid() && h.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        h.current = h.pending.get();
        h.fresh = true;
        h.took = std::chrono::steady_clock::now() - h.started;
    }
    // The trace keeps several cores busy for 5 to 15 milliseconds. The disc turns slowly, so a still
    // view is refreshed 10 times a second; a moving or turning camera up to 30 times, but never
    // sooner than twice the last trace's time, so the traces take at most half of those cores.
    const auto now = std::chrono::steady_clock::now();
    if (!h.pending.valid()) {
        const auto since = now - h.started;
        const double distance = glm::distance(request->camera, request->center);
        const glm::dvec3 forward = glm::transpose(glm::dmat3(request->viewProjection)) * glm::dvec3(0, 0, 1);
        const bool moved = glm::distance(request->camera, h.lastCamera) > distance * 0.002 ||
                           glm::dot(glm::normalize(forward), h.lastForward) < std::cos(glm::radians(2.0));
        const auto quickest = std::max<std::chrono::steady_clock::duration>(std::chrono::milliseconds(33), h.took * 2);
        if (since >= std::max<std::chrono::steady_clock::duration>(std::chrono::milliseconds(100), quickest) || (moved && since >= quickest)) {
            h.started = now;
            h.lastCamera = request->camera;
            h.lastForward = glm::normalize(forward);
            h.pending = std::async(std::launch::async, [next = *request] { return hole::trace(next); });
        }
    }
    return h.current.visible ? &h.current : nullptr;
}

std::optional<mce::TexturePtr> holeImage(mce::TextureGroup& textures) {
    auto& h = holeTexture;
    if (!h.location) h.location = std::make_unique<ResourceLocation>(Core::PathView{"cosmos/black_hole"}, ResourceFileSystem::Raw);
    if (h.fresh || h.uploadedTo != &textures) {
        mce::Image pixels(hole::imageWidth, hole::imageHeight, mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
        pixels.setRawImage(mce::Blob(h.current.pixels.data(), h.current.pixels.size()));
        if (h.uploadedTo != &textures) {
            textures.uploadTexture(*h.location, cg::ImageBuffer(std::move(pixels)));
            h.uploadedTo = &textures;
            if (!h.reported) logger().info("Uploaded the {}x{} black hole image", hole::imageWidth, hole::imageHeight);
            h.reported = true;
        } else if (!textures.updateTextureInPlace(*h.location, cg::ImageBuffer(std::move(pixels)))) {
            h.uploadedTo = nullptr; // Upload afresh next frame.
            return std::nullopt;
        }
        h.fresh = false;
    }
    auto texture = textures.getTexture(*h.location, false, std::nullopt, cg::TextureSetLayerType::Color);
    if (!texture.mClientTexture || texture.mClientTexture->mIsMissingTexture == IsMissingTexture::Yes) {
        h.uploadedTo = nullptr;
        return std::nullopt;
    }
    return texture;
}

// The texture for the black hole shader.
std::optional<mce::TexturePtr> holeShaderTexture(atlas::GeneratedAtlas const& art, hole::Request const& request, mce::TextureGroup& textures) {
    auto& h = holeShader;
    if (!h.location) h.location = std::make_unique<ResourceLocation>(Core::PathView{"cosmos/black_hole_shader"}, ResourceFileSystem::Raw);
    auto constants = hole::shaderConstants(request);
    if (h.uploadedTo != &textures || constants != h.constants) {
        const auto texels = hole::shaderTexture(art, constants);
        mce::Image pixels(hole::shaderTextureWidth, hole::shaderTextureHeight, mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
        pixels.setRawImage(mce::Blob(texels.data(), texels.size()));
        if (h.uploadedTo != &textures) textures.uploadTexture(*h.location, cg::ImageBuffer(std::move(pixels)));
        else if (!textures.updateTextureInPlace(*h.location, cg::ImageBuffer(std::move(pixels)))) {
            h.uploadedTo = nullptr; // Upload afresh next frame.
            return std::nullopt;
        }
        h.uploadedTo = &textures;
        h.constants = std::move(constants);
        if (!h.reported) logger().info("Drawing the black hole with the Cosmic Horizons shader on the graphics card");
        h.reported = true;
    }
    auto texture = textures.getTexture(*h.location, false, std::nullopt, cg::TextureSetLayerType::Color);
    if (!texture.mClientTexture || texture.mClientTexture->mIsMissingTexture == IsMissingTexture::Yes) {
        h.uploadedTo = nullptr;
        return std::nullopt;
    }
    return texture;
}

std::optional<mce::TexturePtr> shaderTexture(mce::TextureGroup& textures, ResourceLocation const& location, mce::TextureGroup*& uploadedTo,
                                             ShaderTexture const* fresh) {
    if (fresh) {
        mce::Image image(fresh->width, fresh->height, mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
        image.setRawImage(mce::Blob(fresh->pixels.data(), fresh->pixels.size()));
        if (uploadedTo != &textures) textures.uploadTexture(location, cg::ImageBuffer(std::move(image)));
        else if (!textures.updateTextureInPlace(location, cg::ImageBuffer(std::move(image)))) {
            uploadedTo = nullptr; // Upload afresh next frame.
            return std::nullopt;
        }
        uploadedTo = &textures;
    }
    auto texture = textures.getTexture(location, false, std::nullopt, cg::TextureSetLayerType::Color);
    if (!texture.mClientTexture || texture.mClientTexture->mIsMissingTexture == IsMissingTexture::Yes) {
        uploadedTo = nullptr;
        return std::nullopt;
    }
    return texture;
}

// The cloud fields that are baked and on the graphics card, by body. Starts baking the others.
std::map<std::size_t, mce::TexturePtr> readyClouds(StarSystem const& system, atlas::GeneratedAtlas const& art, mce::TextureGroup& textures) {
    std::map<std::size_t, mce::TexturePtr> result;
    for (std::size_t b = 0; b < system.bodies.size(); ++b) {
        if (!system.bodies[b].clouds) continue;
        const auto id = system.id + "/" + std::to_string(b);
        auto& cloud = cloudShaders[id];
        if (!cloud.location) {
            cloud.location = std::make_unique<ResourceLocation>(Core::PathView{"cosmos/clouds/" + id}, ResourceFileSystem::Raw);
            cloud.baked = std::async(std::launch::async, [&art, &clouds = *system.bodies[b].clouds] { return clouds::bake(art.lattice, clouds); }).share();
        }
        if (!ready(cloud.baked)) continue;
        const bool fresh = cloud.uploadedTo != &textures;
        if (auto texture = shaderTexture(textures, *cloud.location, cloud.uploadedTo, fresh ? &cloud.baked.get() : nullptr)) {
            if (fresh) logger().info("Uploaded the clouds of {}", system.bodies[b].name);
            result.emplace(b, std::move(*texture));
        }
    }
    return result;
}

std::optional<mce::TexturePtr> ringTexture(StarSystem const& system, atlas::GeneratedAtlas const& art, SpaceFrame::ShaderLayer const& layer, mce::TextureGroup& textures) {
    const auto id = system.id + "/" + std::to_string(layer.body) + "/" + std::to_string(layer.ring);
    auto& ring = ringShaders[id];
    if (!ring.location) ring.location = std::make_unique<ResourceLocation>(Core::PathView{"cosmos/ring/" + id}, ResourceFileSystem::Raw);
    // Orbits move the light a little every frame; a hundredth of a degree does not show.
    bool changed = ring.uploadedTo != &textures || ring.numbers.size() != layer.numbers.size();
    for (std::size_t i = 0; !changed && i < layer.numbers.size(); ++i)
        changed = std::abs(ring.numbers[i] - layer.numbers[i]) > std::max(std::abs(layer.numbers[i]) * 2e-4f, 1e-6f);
    if (!changed) return shaderTexture(textures, *ring.location, ring.uploadedTo, nullptr);
    ring.numbers = layer.numbers;
    const auto texels = rings::shaderTexture(art.rings[layer.body][layer.ring], layer.numbers);
    return shaderTexture(textures, *ring.location, ring.uploadedTo, &texels);
}

SystemArt& artFor(StarSystem const& system) {
    auto& art = arts[system.id];
    if (!art.pixels.valid()) {
        art.location = std::make_unique<ResourceLocation>(Core::PathView{"cosmos/atlas/" + system.id}, ResourceFileSystem::Raw);
        // Cosmic Horizons textures ship in <mod>/cosmos/textures under CC BY-NC-SA 4.0.
        art.pixels = std::async(std::launch::async, [&system, root = textureRoot] { return atlas::generate(system, root); }).share();
    }
    return art;
}

std::optional<mce::TexturePtr> atlasTexture(StarSystem const& system, SystemArt& art, mce::TextureGroup& textures) {
    if (art.uploadedTo != &textures) {
        if (art.pixels.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return std::nullopt;
        const auto& generated = art.pixels.get();
        if (!art.reportedProblems) {
            art.reportedProblems = true;
            for (const auto& file : generated.missing) logger().warn("{}: texture {} not found; using a generated stand-in", system.id, file);
        }
        if (generated.pixels.empty()) return std::nullopt;
        mce::Image image(atlas::width, generated.layout.height(), mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
        image.setRawImage(mce::Blob(generated.pixels.data(), generated.pixels.size()));
        textures.uploadTexture(*art.location, cg::ImageBuffer(std::move(image)));
        art.uploadedTo = &textures;
        logger().info("Uploaded the {}x{} atlas for {}", atlas::width, generated.layout.height(), system.name);
    }
    auto texture = textures.getTexture(*art.location, false, std::nullopt, cg::TextureSetLayerType::Color);
    if (!texture.mClientTexture || texture.mClientTexture->mIsMissingTexture == IsMissingTexture::Yes) {
        if (!art.reportedMissing) logger().warn("{} atlas missing after upload; retrying", system.id);
        art.reportedMissing = true;
        art.uploadedTo = nullptr; // A resource reload may have dropped it.
        return std::nullopt;
    }
    return texture;
}

// Orbits and spin run on the local server's tick count (see SolarClock), so what is drawn agrees
// with /planet. Joined to a remote world, the client's copy of the server tick stands in. Ticks
// come 20 times a second; between them the clock runs on so motion stays smooth.
double solarTicks(ILevel& clientLevel) {
    static std::uint64_t lastTick = ~0ull;
    static std::chrono::steady_clock::time_point changed;
    const auto now = std::chrono::steady_clock::now();
    const std::uint64_t tick = serverTick().value_or(clientLevel.getCurrentServerTick().tickID);
    if (tick != lastTick) lastTick = tick, changed = now;
    return double(tick) + std::min(1.0, std::chrono::duration<double>(now - changed).count() * 20);
}

void submitTo(ScreenContext& screen, OffscreenCaptureDescription const& capture, std::span<SceneVertex const> vertices,
              mce::MaterialPtr const& material, mce::TexturePtr const& texture) {
    if (vertices.empty()) return;
    Tessellator batch(screen.tessellator.mBufferResourceService);
    batch.begin({}, mce::PrimitiveMode::TriangleList, int(vertices.size()), false);
    for (const auto& v : vertices) {
        batch.mNextUV[0].get() = v.uv;
        batch.color(v.color.r, v.color.g, v.color.b, v.color.a);
        batch.vertex(v.position.x, v.position.y, v.position.z);
    }
    MeshHelpers::renderMeshImmediately(screen, batch, material,
        std::variant<std::monostate, mce::TexturePtr, mce::ClientTexture, mce::ServerTexture>{texture}, capture);
}

void submit(ScreenContext& screen, BaseActorRenderContext& context, std::span<SceneVertex const> vertices,
            mce::MaterialPtr const& material, mce::TexturePtr const& texture) {
    if (vertices.empty()) return;
    Tessellator batch(screen.tessellator.mBufferResourceService);
    batch.begin({}, mce::PrimitiveMode::TriangleList, int(vertices.size()), false);
    for (const auto& v : vertices) {
        batch.mNextUV[0].get() = v.uv;
        batch.color(v.color.r, v.color.g, v.color.b, v.color.a);
        batch.vertex(v.position.x, v.position.y, v.position.z);
    }
    MeshHelpers::renderMeshImmediately(screen, batch, material,
        std::variant<std::monostate, mce::TexturePtr, mce::ClientTexture, mce::ServerTexture>{texture},
        *context.mImpl->mOffscreenCaptureDescription);
}

// Whether this is the main view of the world, and not a map, a picture in the menu or the like.
bool drawable(BaseActorRenderContext& context) {
    const auto& screen = context.mScreenContext;
    return context.mImpl && screen.subClientId == 0 && !screen.isDrawingUI && !screen.isDrawingFirstPersonObjects && !context.mIsRenderingOnMap &&
           context.mImpl->mOffscreenCaptureDescription->index() == 0 && !screen.tessellator.mBufferResourceService.expired();
}

// Where the camera is in what is drawn now, whose (0, 0, 0) is the player's eyes: the third-person
// views keep the player there and step the view matrix back instead.
glm::dvec3 cameraStep(ScreenContext& screen) {
    const glm::dmat4 view(*(*screen.camera.viewMatrixStack).top()._m);
    return -(glm::transpose(glm::dmat3(view)) * glm::dvec3(view[3]));
}

// The world position that is (0, 0, 0) to what is drawn now.
glm::dvec3 renderOrigin(BaseActorRenderContext& context) {
    if (const auto ship = shipViewOrigin()) return *ship;
    // Entities are drawn around the camera's target; the camera less its step should be the same.
    const auto &at = *context.mImpl->mCameraPosition, &target = *context.mImpl->mCameraTargetPosition;
    const glm::dvec3 camera(at.x, at.y, at.z), eyes(target.x, target.y, target.z), stepped = camera - cameraStep(context.mScreenContext);
    const bool known = glm::distance(eyes, camera) < 64;
    static bool told = false;
    if (known && !told && glm::distance(eyes, stepped) > 0.3) {
        told = true;
        logger().warn("The camera ({:.2f} {:.2f} {:.2f}) less its step ({:.2f} {:.2f} {:.2f}) is not its target ({:.2f} {:.2f} {:.2f})", camera.x, camera.y,
                      camera.z, stepped.x, stepped.y, stepped.z, eyes.x, eyes.y, eyes.z);
    }
    return known ? eyes : stepped;
}

void drawSpace(StarSystem const& system, BaseActorRenderContext& context, mce::TextureGroup& textures, double ticks) {
    auto& screen = context.mScreenContext;
    if (!context.mImpl || screen.subClientId != 0 || screen.isDrawingUI ||
        screen.isDrawingFirstPersonObjects || context.mIsRenderingOnMap ||
        context.mImpl->mOffscreenCaptureDescription->index() != 0) return;
    if (screen.tessellator.mBufferResourceService.expired()) return;

    auto& art = artFor(system);
    const auto texture = atlasTexture(system, art, textures);
    if (!texture) return;
    const auto& generated = art.pixels.get();
    static const HashedString opaqueName{"particles_opaque"}, glowName{"particles_add"}, hazeName{"particles_blend"};
    const mce::MaterialPtr opaque(mce::RenderMaterialGroup::common(), opaqueName);
    const mce::MaterialPtr glow(mce::RenderMaterialGroup::common(), glowName);
    const mce::MaterialPtr haze(mce::RenderMaterialGroup::common(), hazeName);
    if (!opaque.mRenderMaterialInfoPtr) {
        logger().error("World material particles_opaque unavailable, hiding space");
        visible = false;
        return;
    }

    // The scene is built around the camera itself, so its view only turns.
    const auto step = cameraStep(screen);
    const glm::dvec3 eye = renderOrigin(context) + step;
    CameraView view{glm::dmat4(glm::dmat3(*(*screen.camera.viewMatrixStack).top()._m)), glm::dmat4(*(*screen.camera.projectionMatrixStack).top()._m),
                          shadersLoaded(), shadersLoaded(), {}};
    const auto cloudTextures = view.shaderRings ? readyClouds(system, generated, textures) : std::map<std::size_t, mce::TexturePtr>{};
    for (const auto& [body, texture] : cloudTextures) view.shaderClouds.push_back(body);
    const auto detailTextures = readyDetails(system, textures);
    std::vector<std::size_t> detailed;
    for (const auto& [body, texture] : detailTextures) detailed.push_back(body);
    buildSpaceFrame(system, generated, eye, ticks, frame, &view, &detailed);
    advanceDetails(system, frame.detailCandidates, ticks, textures);

    auto& world = *screen.camera.worldMatrixStack;
    const auto scope = world.pushIdentity(false);
    world.getTop()._m = glm::translate(glm::mat4(1), glm::vec3(step));
    submit(screen, context, frame.opaque, opaque, *texture);
    for (const auto& mesh : frame.details)
        for (const auto& [body, surface] : detailTextures)
            if (body == mesh.body) submit(screen, context, mesh.vertices, opaque, surface);
    // Translucent layers write no depth and go last: additive city lights, discs, glows and lens
    // flares, then the clouds, atmospheres and rings, farthest first.
    if (glow.mRenderMaterialInfoPtr) submit(screen, context, frame.glow, glow, *texture);
    if (haze.mRenderMaterialInfoPtr) {
        std::size_t from = 0;
        const auto submitHaze = [&](std::size_t to) {
            submit(screen, context, std::span(frame.haze).subspan(from, to - from), haze, *texture);
            from = to;
        };
        for (const auto& layer : frame.layers) {
            submitHaze(layer.after);
            if (layer.kind == SpaceFrame::ShaderLayer::Clouds) {
                noteShaderFrame(ShaderUse::Clouds);
                submit(screen, context, layer.vertices, haze, cloudTextures.at(layer.body));
            } else if (const auto strip = ringTexture(system, generated, layer, textures)) {
                noteShaderFrame(ShaderUse::Rings);
                submit(screen, context, layer.vertices, haze, *strip);
            }
        }
        submitHaze(frame.haze.size());
    }
    // The black hole replaces what is behind it, so it goes over everything else.
    if (view.shaderHole) {
        if (frame.holeRequest && haze.mRenderMaterialInfoPtr)
            if (const auto texture = holeShaderTexture(generated, *frame.holeRequest, textures)) {
                noteShaderFrame(ShaderUse::BlackHole);
                submit(screen, context, hole::shaderCube(*frame.holeRequest, frame.holeScale), haze, *texture);
            }
    } else if (const auto* image = advanceHole(frame.holeRequest); image && haze.mRenderMaterialInfoPtr) {
        if (const auto texture = holeImage(textures)) submit(screen, context, holeQuad(*image, frame.holeDepth), haze, *texture);
    }
    if (!submitted) {
        submitted = true;
        logger().info("Rendering {} at tick {:.0f}, {} clock ({} opaque, {} glow and {} haze vertices)", system.name, ticks, serverTick() ? "server" : "client", frame.opaque.size(), frame.glow.size(), frame.haze.size());
    }
}

// ---- Storms -------------------------------------------------------------------------------------
// Funnels of the local server's storms (see Storms), drawn as Cosmic Horizons does (see Tornado.h):
// a solid body with depth and the blocks flying around it, then the shaded surface and its shell.
struct StormScene {
    std::optional<storm::Art> art;
    bool tried{}, logged{}, textureLogged{};
    mce::TextureGroup* uploadedTo{};   // The numbers and noise for the shader.
    mce::TextureGroup* whiteAt{};
    std::vector<std::vector<float>> rows;
    storm::FunnelMesh mesh;
    storm::SkyMood mood;
    double moodAt = -1;
    struct Block {
        std::optional<mce::TexturePtr> texture;
        mce::TextureGroup* at{};
        int tries{};
    };
    std::map<std::string, Block> blocks; // Textures of the flying blocks.
} stormScene;

// What the sky pass last saw; it runs before the world pass.
struct SkyNow {
    storm::Daylight light;
    double sunHeight = 1;
} skyNow;

std::optional<mce::TexturePtr> uploadOnce(mce::TextureGroup& textures, ResourceLocation const& location, mce::TextureGroup*& uploadedTo, int width,
                                          int height, std::span<std::uint8_t const> rgba) {
    if (uploadedTo != &textures) {
        mce::Image image(width, height, mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
        image.setRawImage(mce::Blob(rgba.data(), rgba.size()));
        textures.uploadTexture(location, cg::ImageBuffer(std::move(image)));
        uploadedTo = &textures;
    }
    auto texture = textures.getTexture(location, false, std::nullopt, cg::TextureSetLayerType::Color);
    if (!texture.mClientTexture || texture.mClientTexture->mIsMissingTexture == IsMissingTexture::Yes) {
        uploadedTo = nullptr; // A resource reload may have dropped it.
        return std::nullopt;
    }
    return texture;
}

std::optional<mce::TexturePtr> whiteTexture(mce::TextureGroup& textures) {
    static const std::vector<std::uint8_t> white(4 * 4 * 4, 255);
    static const ResourceLocation location(Core::PathView{"cosmos/plain_white"}, ResourceFileSystem::Raw);
    return uploadOnce(textures, location, stormScene.whiteAt, 4, 4, white);
}

// Our own blocks' pictures come from the mod folder, the game's from the game.
std::optional<mce::TexturePtr> blockTexture(mce::TextureGroup& textures, std::string const& name) {
    auto& block = stormScene.blocks[name];
    if (block.at != &textures) block = StormScene::Block{std::nullopt, &textures, 0};
    if (block.texture || block.tries >= 100) return block.texture;
    ++block.tries;
    if (name.starts_with("textures/blocks/cosmos/")) {
        block.tries = 100;
        const auto folder = ll::mod::NativeMod::current()->getModDir() / "resource_packs" / "cosmos";
        for (const char* end : {"", "_side", "_top"})
            if (const auto image = meteor::loadImage(folder / (name + end + ".png"))) {
                mce::TextureGroup* at = nullptr;
                return block.texture = uploadOnce(textures, ResourceLocation(Core::PathView{"cosmos/debris/" + name.substr(23)}, ResourceFileSystem::Raw), at,
                                                  image->width, image->height, image->rgba);
            }
        return std::nullopt;
    }
    auto texture = textures.getTexture(ResourceLocation(Core::PathView{name}), false, std::nullopt, cg::TextureSetLayerType::Color);
    if (texture.mClientTexture && texture.mClientTexture->mIsMissingTexture != IsMissingTexture::Yes) block.texture = texture;
    return block.texture;
}

void drawStorms(StormDraw storms, BaseActorRenderContext& context, mce::TextureGroup& textures, double ticks) {
    auto& screen = context.mScreenContext;
    if (!drawable(context)) return;
    auto& scene = stormScene;
    auto& funnels = storms.funnels;
    const auto eye = renderOrigin(context);
    // The server moves them once a tick; between ticks they glide from where they were.
    const double between = std::clamp(ticks - double(storms.tick), 0.0, 1.0);
    for (auto& f : funnels) f.base = glm::mix(f.previous, f.base, between), f.age += between - 1;
    if (scene.moodAt >= 0) scene.mood.step(funnels, eye, skyNow.sunHeight, ticks - scene.moodAt);
    scene.moodAt = ticks;
    if (funnels.empty()) return;

    if (!scene.tried) {
        scene.tried = true;
        const auto root = ll::mod::NativeMod::current()->getModDir() / "cosmos";
        scene.art = storm::loadArt(root / "models", root / "textures" / "universe" / "misc" / "noise.png");
        if (!scene.art) logger().warn("Could not read the tornado models in cosmos/models; storms will be invisible");
    }
    if (!scene.art) return;
    static const HashedString opaqueName{"particles_opaque"}, hazeName{"particles_blend"};
    const mce::MaterialPtr opaque(mce::RenderMaterialGroup::common(), opaqueName), haze(mce::RenderMaterialGroup::common(), hazeName);
    if (!haze.mRenderMaterialInfoPtr || !opaque.mRenderMaterialInfoPtr) return;
    const auto white = whiteTexture(textures);
    if (!white) return;

    // Farthest first so nearer funnels blend over them.
    std::sort(funnels.begin(), funnels.end(), [&](auto const& a, auto const& b) { return glm::distance(a.base, eye) > glm::distance(b.base, eye); });
    if (funnels.size() > std::size_t(storm::maxSlots)) funnels.erase(funnels.begin(), funnels.end() - storm::maxSlots);
    const auto& light = skyNow.light;
    std::optional<mce::TexturePtr> shader;
    if (shadersLoaded()) {
        std::vector<std::vector<float>> rows;
        for (const auto& f : funnels) rows.push_back(storm::shaderNumbers(f, light));
        static const ResourceLocation location(Core::PathView{"cosmos/storm_shader"}, ResourceFileSystem::Raw);
        const bool fresh = scene.uploadedTo != &textures || rows != scene.rows;
        std::optional<ShaderTexture> texels;
        if (fresh) texels = storm::shaderTexture(*scene.art, rows), scene.rows = std::move(rows);
        shader = shaderTexture(textures, location, scene.uploadedTo, texels ? &*texels : nullptr);
    }
    auto& mesh = scene.mesh;
    mesh.solid.clear();
    auto& world = *screen.camera.worldMatrixStack;
    const auto scope = world.pushIdentity(false);
    world.getTop()._m = glm::mat4(1);
    std::map<std::string, std::vector<SceneVertex>> debris;
    const double brightness = 0.25 + 0.75 * std::clamp((skyNow.sunHeight + 0.15) / 0.4, 0.0, 1.0);
    // Core and shell of each funnel are kept apart: every core goes first, as in TornadoRenderer.
    mesh.core.clear(), mesh.shell.clear();
    for (std::size_t i = 0; i < funnels.size(); ++i) {
        storm::buildFunnel(funnels[i], *scene.art, light, eye, ticks, shader ? int(i) : -1, mesh);
        storm::buildDebris(funnels[i], eye, ticks, brightness, debris);
    }
    submit(screen, context, mesh.solid, opaque, *white);
    for (auto& [name, blocks] : debris) {
        const auto texture = blockTexture(textures, name);
        if (!texture) // Plain cubes in the ground's colour until its picture is there.
            for (auto& v : blocks) v.color *= glm::vec4(funnels.back().ground, 1);
        submit(screen, context, blocks, opaque, texture ? *texture : *white);
    }
    if (shader) noteShaderFrame(ShaderUse::Storms);
    submit(screen, context, mesh.core, haze, shader ? *shader : *white);
    submit(screen, context, mesh.shell, haze, shader ? *shader : *white);
    if (!scene.logged) {
        scene.logged = true;
        logger().info("Drawing {} storm funnels {} ({} solid, {} core and {} shell vertices, {} kinds of flying blocks)", funnels.size(),
                      shader ? "with the Cosmic Horizons shader" : "without the shader", mesh.solid.size(), mesh.core.size(), mesh.shell.size(), debris.size());
    }
}

void forgetStorms() {
    stormScene.uploadedTo = stormScene.whiteAt = nullptr;
    stormScene.blocks.clear();
    stormScene.mood = {};
    stormScene.moodAt = -1;
}

// ---- Meteors -----------------------------------------------------------------------------------
// Falling meteors (see Weather) as Cosmic Horizons draws them: the rock model with its atlas, a
// glowing front and a flickering flame trail, and their shards as small spinning magma blocks.
struct MeteorTextures {
    mce::TexturePtr atlas, white, magma;
};
std::optional<meteor::Models> meteorModels;
bool meteorModelsTried{}, meteorsLogged{};
int magmaTries{};

std::optional<mce::TexturePtr> uploaded(mce::TextureGroup& textures, char const* name, int width, int height, std::span<std::uint8_t const> rgba) {
    const ResourceLocation location(Core::PathView{name}, ResourceFileSystem::Raw);
    if (meteorTexturesAt != &textures) {
        mce::Image image(width, height, mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
        image.setRawImage(mce::Blob(rgba.data(), rgba.size()));
        textures.uploadTexture(location, cg::ImageBuffer(std::move(image)));
    }
    auto texture = textures.getTexture(location, false, std::nullopt, cg::TextureSetLayerType::Color);
    if (!texture.mClientTexture || texture.mClientTexture->mIsMissingTexture == IsMissingTexture::Yes) return std::nullopt;
    return texture;
}

std::optional<MeteorTextures> meteorTextures(mce::TextureGroup& textures) {
    static std::optional<meteor::Image> atlasImage;
    static bool atlasTried{};
    if (!atlasTried) {
        atlasTried = true;
        atlasImage = meteor::loadImage(ll::mod::NativeMod::current()->getModDir() / "cosmos" / "textures" / "universe" / "misc" / "meteor_atlas.png");
        if (!atlasImage) logger().warn("Could not read the meteor atlas; meteors will show as their trails only");
    }
    if (!atlasImage) return std::nullopt;
    static const std::array<std::uint8_t, 16 * 4> whitePixels = [] {
        std::array<std::uint8_t, 16 * 4> p{};
        p.fill(255);
        return p;
    }();
    const auto atlas = uploaded(textures, "cosmos/meteor_atlas", atlasImage->width, atlasImage->height, atlasImage->rgba);
    const auto white = uploaded(textures, "cosmos/white", 4, 4, whitePixels);
    const bool fresh = meteorTexturesAt != &textures;
    meteorTexturesAt = &textures;
    if (!atlas || !white) {
        meteorTexturesAt = nullptr; // A resource reload may have dropped them.
        return std::nullopt;
    }
    if (fresh) magmaTries = 0;
    // Shards are magma blocks: the game's own texture once it has it, the atlas until then.
    static const ResourceLocation magmaLocation(Core::PathView{"textures/blocks/magma"});
    static std::optional<mce::TexturePtr> magma;
    if (fresh) magma.reset();
    if (!magma && magmaTries < 200) {
        ++magmaTries;
        auto texture = textures.getTexture(magmaLocation, false, std::nullopt, cg::TextureSetLayerType::Color);
        if (texture.mClientTexture && texture.mClientTexture->mIsMissingTexture != IsMissingTexture::Yes) magma = texture;
    }
    return MeteorTextures{*atlas, *white, magma ? *magma : *atlas};
}

std::vector<SceneVertex> shardVertices;
meteor::Frame meteorFrame;

void drawMeteors(WeatherDraw const& draw, BaseActorRenderContext& context, mce::TextureGroup& textures, double ticks) {
    auto& screen = context.mScreenContext;
    if (!drawable(context)) return;
    if (!meteorModelsTried) {
        meteorModelsTried = true;
        meteorModels = meteor::loadModels(ll::mod::NativeMod::current()->getModDir() / "cosmos" / "meteors.json");
        if (!meteorModels) logger().warn("Could not read cosmos/meteors.json; meteors will show as their trails only");
    }
    if (!meteorModels) return;
    static const HashedString opaqueName{"particles_opaque"}, addName{"particles_add"}, blendName{"particles_blend"};
    const mce::MaterialPtr opaque(mce::RenderMaterialGroup::common(), opaqueName), add(mce::RenderMaterialGroup::common(), addName),
        blend(mce::RenderMaterialGroup::common(), blendName);
    if (!opaque.mRenderMaterialInfoPtr || !add.mRenderMaterialInfoPtr || !blend.mRenderMaterialInfoPtr) return;
    const auto texture = meteorTextures(textures);
    if (!texture) return;
    const auto eye = renderOrigin(context);
    // The server moves them once a tick; between ticks they glide from where they were.
    const double between = std::clamp(ticks - double(draw.tick), 0.0, 1.0);
    const double seconds = ticks / 20;
    meteorFrame.rock.clear(), meteorFrame.glow.clear(), meteorFrame.flame.clear();
    for (const auto& m : draw.meteors) {
        const auto model = meteorModels->find(meteor::typeName(m.material, m.tier));
        if (model == meteorModels->end()) continue;
        meteor::buildMeteor(model->second, {glm::mix(m.previous, m.position, between), m.heading, m.material, m.tier, m.heat}, eye, seconds, meteorFrame);
    }
    shardVertices.clear();
    for (const auto& s : draw.shards)
        meteor::buildShard(glm::mix(s.previous, s.position, between), s.age + between, s.spin, eye, shardVertices);
    auto& world = *screen.camera.worldMatrixStack;
    const auto scope = world.pushIdentity(false);
    world.getTop()._m = glm::mat4(1);
    submit(screen, context, meteorFrame.rock, opaque, texture->atlas);
    submit(screen, context, shardVertices, opaque, texture->magma);
    submit(screen, context, meteorFrame.glow, add, texture->white);
    submit(screen, context, meteorFrame.flame, blend, texture->white);
    if (!meteorsLogged && !meteorFrame.rock.empty()) {
        meteorsLogged = true;
        logger().info("Drawing {} meteors ({} rock, {} glow and {} flame vertices) and {} shards", draw.meteors.size(), meteorFrame.rock.size(),
                      meteorFrame.glow.size(), meteorFrame.flame.size(), draw.shards.size());
    }
}

// ---- Ships --------------------------------------------------------------------------------------
// The Steel Ship as Cosmic Horizons draws it (see flight/ShipModel), wherever its flight has taken
// it; the entity itself has no model.
struct ShipScene {
    std::optional<flight::Model> model;
    std::optional<meteor::Image> albedo, emissive;
    bool tried{}, logged{};
    mce::TextureGroup *albedoAt{}, *emissiveAt{}, *whiteAt{};
    flight::ShipMesh mesh;
} shipScene;
void forgetShips() { shipScene.albedoAt = shipScene.emissiveAt = nullptr; }

// Ships of a world someone else runs: only their place and heading are known.
std::vector<ShipSight> remoteShips(Level& level, int dimension, float alpha) {
    std::vector<ShipSight> out;
    for (auto* actor : level.getRuntimeActorList()) {
        if (!actor || !isShip(*actor) || int(actor->getDimensionId()) != dimension) continue;
        const auto at = actor->getInterpolatedPosition(alpha);
        ShipSight ship{actor->getOrCreateUniqueID().rawID, {}, std::nullopt};
        ship.pose.position = {at.x, at.y, at.z};
        ship.pose.rotation = glm::angleAxis(-glm::radians(double(actor->getRotation().y) + 180), glm::dvec3(0, 1, 0));
        ship.pose.landing = 1, ship.pose.cabin = 1, ship.pose.landedCabin = true;
        out.push_back(ship);
    }
    return out;
}

void drawShips(std::vector<ShipSight> const& ships, StarSystem const* system, BaseActorRenderContext& context, mce::TextureGroup& textures, double ticks) {
    if (ships.empty() || !drawable(context)) return;
    auto& scene = shipScene;
    if (!scene.tried) {
        scene.tried = true;
        const auto root = ll::mod::NativeMod::current()->getModDir() / "cosmos";
        scene.model = flight::loadModel(root / "ship.json");
        scene.albedo = meteor::loadImage(root / "textures" / "ship" / "albedo.png");
        scene.emissive = meteor::loadImage(root / "textures" / "ship" / "emissive.png");
        if (!scene.model || !scene.albedo || !scene.emissive) logger().warn("Could not read cosmos/ship.json and its textures; ships will be invisible");
        else
            for (std::size_t i = 0; i < scene.albedo->rgba.size(); ++i)
                if (i % 4 != 3) scene.albedo->rgba[i] = std::uint8_t(std::min(scene.albedo->rgba[i] * flight::hullGain, 255.0));
    }
    if (!scene.model || !scene.albedo || !scene.emissive) return;
    static const HashedString cutoutName{"particles_alpha"}, opaqueName{"particles_opaque"}, addName{"particles_add"};
    const mce::MaterialPtr cutout(mce::RenderMaterialGroup::common(), cutoutName), opaque(mce::RenderMaterialGroup::common(), opaqueName),
        add(mce::RenderMaterialGroup::common(), addName);
    const auto& hull = cutout.mRenderMaterialInfoPtr ? cutout : opaque;
    if (!hull.mRenderMaterialInfoPtr) return;
    static const ResourceLocation albedoAt(Core::PathView{"cosmos/ship_albedo"}, ResourceFileSystem::Raw), emissiveAt(Core::PathView{"cosmos/ship_emissive"}, ResourceFileSystem::Raw);
    const auto albedo = uploadOnce(textures, albedoAt, scene.albedoAt, scene.albedo->width, scene.albedo->height, scene.albedo->rgba);
    const auto emissive = uploadOnce(textures, emissiveAt, scene.emissiveAt, scene.emissive->width, scene.emissive->height, scene.emissive->rgba);
    const auto white = whiteTexture(textures);
    if (!albedo || !emissive || !white) return;

    const auto world0 = renderOrigin(context);
    const auto eye = world0 + cameraStep(context.mScreenContext);
    scene.mesh.clear();
    for (const auto& ship : ships) {
        if (glm::distance(ship.pose.position, eye) > 512) continue;
        flight::Light light{skyNow.light.toSun, true};
        if (system) { // The nearest star.
            double nearest = 1e300;
            light = {{0, 1, 0}, false};
            for (std::size_t i = 0; i < system->bodies.size(); ++i) {
                if (system->bodies[i].kind != BodyKind::Star) continue;
                const auto to = bodyCenter(*system, i, ticks) - ship.pose.position;
                const double distance = glm::length(to);
                if (distance > 1 && distance < nearest) nearest = distance, light.toSun = to / distance;
            }
        }
        flight::buildShip(*scene.model, ship.pose, light, world0, eye, ticks / 20, scene.mesh);
    }
    auto& screen = context.mScreenContext;
    auto& world = *screen.camera.worldMatrixStack;
    const auto scope = world.pushIdentity(false);
    world.getTop()._m = glm::mat4(1);
    submit(screen, context, scene.mesh.hull, hull, *albedo);
    if (add.mRenderMaterialInfoPtr) {
        submit(screen, context, scene.mesh.lamps, add, *emissive);
        submit(screen, context, scene.mesh.plume, add, *white);
    }
    if (!scene.logged && !scene.mesh.hull.empty()) {
        scene.logged = true;
        logger().info("Drawing {} ships ({} hull vertices, {})", ships.size(), scene.mesh.hull.size(), cutout.mRenderMaterialInfoPtr ? "cut-out" : "no cut-out material");
    }
}

LL_TYPE_INSTANCE_HOOK(WorldPass, ll::memory::HookPriority::Normal, LevelRendererPlayer,
                      &LevelRendererPlayer::$renderBlockEntities, void,
                      BaseActorRenderContext& context, bool alphaLayer) {
    origin(context, alphaLayer);
    if (alphaLayer) return;
    std::scoped_lock lock(stateMutex);
    noteWorldFrame();
    noteShipFrame();
    if (drawable(context)) checkShipView(*(*context.mScreenContext.camera.viewMatrixStack).top()._m);
    if (!visible || !mTextureGroup || !mDimension) return;
    try {
        if (const auto* system = systemInDimension(mDimension->getDimensionId(), *mDimension->mName))
            drawSpace(*system, context, *mTextureGroup, solarTicks(mDimension->mLevel));
        else {
            const auto key = dimensionKey(int(mDimension->getDimensionId()), *mDimension->mName);
            drawStorms(stormFunnels(key), context, *mTextureGroup, solarTicks(mDimension->mLevel));
            if (const auto weather = weatherDraw(key); !weather.meteors.empty() || !weather.shards.empty())
                drawMeteors(weather, context, *mTextureGroup, solarTicks(mDimension->mLevel));
        }
        const int dimension = int(mDimension->getDimensionId());
        const auto ships = serverTick() ? shipsIn(dimension, *mDimension->mName)
                                        : remoteShips(static_cast<Level&>(mLevel), dimension, context.mFrameAlpha);
        drawShips(ships, systemInDimension(dimension, *mDimension->mName), context, *mTextureGroup, solarTicks(mDimension->mLevel));
    } catch (const std::exception& error) {
        visible = false;
        logger().error("Space draw failed: {}", error.what());
    }
}
}

// ---- Planet skies -----------------------------------------------------------------------------
// On a planet the sky is the planet's own (Cosmic Horizons SkyRenderer): its skybox and the
// bodies listed in its "sky" block. Airless bodies show only those on black; bodies with air keep
// the vanilla sky pass, recoloured, and the skybox fades out by day.
struct SkyPlanet {
    StarSystem const* system{};
    Body const* body{};
};
SkyPlanet skyPlanetFor(std::string const& dimension) {
    static std::map<std::string, SkyPlanet> cache;
    if (const auto it = cache.find(dimension); it != cache.end()) return it->second;
    SkyPlanet found;
    for (const auto& system : universe().systems)
        for (const auto& body : system.bodies)
            if (body.landing && body.landing->dimension == dimension && body.sky && dimension != "minecraft:overworld") found = {&system, &body};
    return cache[dimension] = found;
}
SpaceFrame skyFrame;
bool skyLogged{};

mce::Color tint(glm::dvec3 color, double scale, float alpha = 1) {
    return mce::Color(float(color.r * scale), float(color.g * scale), float(color.b * scale), alpha);
}

void drawPlanetSky(SkyPlanet const& planet, ScreenContext& screen, mce::TextureGroup& textures, double dayDegrees, double dayTime, double sunHeight) {
    if (screen.tessellator.mBufferResourceService.expired()) return;
    auto& art = artFor(*planet.system);
    const auto texture = atlasTexture(*planet.system, art, textures);
    if (!texture) return;
    const auto& sky = *planet.body->sky;
    const float boxAlpha = skyboxFade(sky.fade, sunHeight);
    buildPlanetSky(*planet.system, art.pixels.get(), {&sky, dayDegrees, dayTime, sky.air ? boxAlpha : 1.0f}, skyFrame);
    static const HashedString glowName{"particles_add"}, hazeName{"particles_blend"};
    const mce::MaterialPtr glow(mce::RenderMaterialGroup::common(), glowName);
    const mce::MaterialPtr haze(mce::RenderMaterialGroup::common(), hazeName);
    if (!haze.mRenderMaterialInfoPtr) return;
    const OffscreenCaptureDescription capture{};
    auto& world = *screen.camera.worldMatrixStack;
    const auto scope = world.pushIdentity(false);
    world.getTop()._m = glm::translate(glm::mat4(1), glm::vec3(cameraStep(screen)));
    // Nothing here writes depth, so the order is the painter's: skybox, star glow, then bodies
    // farthest first; the terrain drawn after the sky covers all of it.
    submitTo(screen, capture, skyFrame.opaque, haze, *texture);
    if (glow.mRenderMaterialInfoPtr) submitTo(screen, capture, skyFrame.glow, glow, *texture);
    submitTo(screen, capture, skyFrame.haze, haze, *texture);
    if (!skyLogged) {
        skyLogged = true;
        logger().info("Drawing the sky of {} ({} skybox, {} glow and {} body vertices)", planet.body->name, skyFrame.opaque.size(),
                      skyFrame.glow.size(), skyFrame.haze.size());
    }
}

// ---- Auroras ------------------------------------------------------------------------------------
// Cosmic Horizons' aurora curtains (see weather/Aurora), drawn last in the sky pass with additive
// light: the terrain drawn after the sky covers them.
std::optional<mce::TexturePtr> auroraTexture(mce::TextureGroup& textures) {
    static const ResourceLocation location(Core::PathView{"cosmos/aurora_rays"}, ResourceFileSystem::Raw);
    if (auroraTextureAt != &textures) {
        auto pixels = aurora::rayTexture();
        mce::Image image(aurora::textureWidth, aurora::textureHeight, mce::ImageFormat::RGBA8Unorm, mce::ImageUsage::SRGB);
        image.setRawImage(mce::Blob(pixels.data(), pixels.size()));
        textures.uploadTexture(location, cg::ImageBuffer(std::move(image)));
        auroraTextureAt = &textures;
    }
    auto texture = textures.getTexture(location, false, std::nullopt, cg::TextureSetLayerType::Color);
    if (!texture.mClientTexture || texture.mClientTexture->mIsMissingTexture == IsMissingTexture::Yes) {
        auroraTextureAt = nullptr;
        return std::nullopt;
    }
    return texture;
}

struct AuroraDraw {
    aurora::Fade fade;
    std::chrono::steady_clock::time_point last{};
    double builtAt = -1, builtBlend = -1;
    AuroraWeather const* builtFor{};
    std::vector<SceneVertex> mesh;
    bool logged = false;
    // With the shader: the pillars' numbers, and where the eye was when they went up.
    std::optional<aurora::Field> field;
    mce::TextureGroup* numbersAt{};
    glm::dvec3 eye{};
} auroraDraw;

static void forgetAurora() { auroraDraw.numbersAt = nullptr, auroraDraw.field.reset(); }

// The curtains fill about 2400 blocks of sky; drawn shrunk around the eye like the rest of it.
constexpr double auroraScale = 30 / (aurora::fadeEnd * 1.2);

void drawAurora(std::string const& dimension, ScreenContext& screen, mce::TextureGroup& textures, double timeOfDay, std::int64_t dayTime,
                double ticks) {
    const auto now = std::chrono::steady_clock::now();
    const double elapsed = auroraDraw.last == std::chrono::steady_clock::time_point{} ? 0 : std::chrono::duration<double>(now - auroraDraw.last).count();
    auroraDraw.last = now;
    const auto* colors = auroraOf(dimension);
    // AuroraBlend.update: aurora nights, in a listed biome, as dark as the stars are bright.
    const bool shown = colors && (auroraAlways() || (aurora::auroraDay(dayTime) && auroraBiomeHere()));
    const double blend = auroraDraw.fade.step(shown ? aurora::visibility(timeOfDay) : 0.0, elapsed);
    if (blend <= 0 || !colors || screen.tessellator.mBufferResourceService.expired()) return;
    static const HashedString glowName{"particles_add"};
    const mce::MaterialPtr glow(mce::RenderMaterialGroup::common(), glowName);
    if (!glow.mRenderMaterialInfoPtr) return;
    const bool shaded = shadersLoaded();
    auto texture = shaded ? std::nullopt : auroraTexture(textures);
    if (!shaded && !texture) return;
    const auto eye = cameraStep(screen);
    // The curtains drift slowly: twenty builds a second are smooth.
    const double seconds = ticks / 20;
    if (shaded) {
        const bool fresh = !auroraDraw.field || auroraDraw.builtFor != colors || std::abs(seconds - auroraDraw.builtAt) > 0.05;
        if (fresh) {
            auroraDraw.mesh.clear();
            auroraDraw.field = aurora::field(seconds);
            aurora::buildPillars(*auroraDraw.field, auroraScale, auroraDraw.mesh);
            auroraDraw.builtAt = seconds, auroraDraw.builtFor = colors;
        }
        static const ResourceLocation location(Core::PathView{"cosmos/aurora_shader"}, ResourceFileSystem::Raw);
        std::optional<ShaderTexture> numbers;
        if (fresh || auroraDraw.numbersAt != &textures || std::abs(blend - auroraDraw.builtBlend) > 0.004 || glm::distance(eye, auroraDraw.eye) > 0.02) {
            numbers = aurora::shaderTexture(*colors, *auroraDraw.field, blend, eye);
            auroraDraw.builtBlend = blend, auroraDraw.eye = eye;
        }
        texture = shaderTexture(textures, location, auroraDraw.numbersAt, numbers ? &*numbers : nullptr);
        if (!texture) return;
        noteShaderFrame(ShaderUse::Auroras);
    } else if (auroraDraw.field || auroraDraw.builtFor != colors || std::abs(seconds - auroraDraw.builtAt) > 0.05 || std::abs(blend - auroraDraw.builtBlend) > 0.01) {
        auroraDraw.field.reset();
        auroraDraw.mesh.clear();
        aurora::build(*colors, seconds, blend, auroraScale, auroraDraw.mesh);
        auroraDraw.builtAt = seconds, auroraDraw.builtBlend = blend, auroraDraw.builtFor = colors;
    }
    const OffscreenCaptureDescription capture{};
    auto& world = *screen.camera.worldMatrixStack;
    const auto scope = world.pushIdentity(false);
    world.getTop()._m = glm::translate(glm::mat4(1), glm::vec3(eye));
    submitTo(screen, capture, auroraDraw.mesh, glow, *texture);
    if (!auroraDraw.logged && !auroraDraw.mesh.empty()) {
        auroraDraw.logged = true;
        logger().info("Drawing an aurora over {} ({} vertices, {})", dimension, auroraDraw.mesh.size(),
                      shaded ? "with the Cosmic Horizons shader" : "without the shader");
    }
}

// A storm nearby darkens the sky (StormSky). Returns the colours as they were.
using SkyColors = std::array<mce::Color, 4>;
std::array<mce::Color*, 4> colorsOf(ViewRenderData& data) {
    return {&data.mSkyColor.get(), &data.mSkyZenithColor.get(), &data.mSkyHorizonColor.get(), &data.mFogColor.get()};
}
std::optional<SkyColors> darken(ViewRenderData& data) {
    if (stormScene.mood.blend <= 0) return std::nullopt;
    const auto colors = colorsOf(data);
    const SkyColors before{*colors[0], *colors[1], *colors[2], *colors[3]};
    for (auto* color : colors) {
        const auto dark = stormScene.mood.tint({color->r, color->g, color->b});
        *color = mce::Color(float(dark.r), float(dark.g), float(dark.b), color->a);
    }
    return before;
}
void restore(ViewRenderData& data, std::optional<SkyColors> const& before) {
    const auto colors = colorsOf(data);
    for (std::size_t i = 0; before && i < colors.size(); ++i) *colors[i] = (*before)[i];
}
// What the storms need to know about the sky.
void noteSky(ViewRenderData const& data, glm::dvec3 toSun, double timeOfDay) {
    const auto& sky = data.mSkyColor.get();
    skyNow.light = {toSun, {sky.r, sky.g, sky.b}, aurora::visibility(timeOfDay) / 2};
    skyNow.sunHeight = toSun.y;
}

LL_TYPE_INSTANCE_HOOK(PlanetSkyPass, ll::memory::HookPriority::Normal, LevelRendererCamera, &LevelRendererCamera::renderSky, void,
                      ScreenContext& screen, ViewRenderObject const& view, BaseSceneDirectionalLightRenderData const& light) {
    Dimension* dimension = mDimension;
    std::unique_lock lock(stateMutex);
    const auto planet = visible && dimension ? skyPlanetFor(*dimension->mName) : SkyPlanet{};
    if (!planet.body || screen.subClientId != 0) {
        if (screen.subClientId != 0 || !dimension) {
            lock.unlock();
            origin(screen, view, light);
            return;
        }
        auto& data = const_cast<ViewRenderObject&>(view).mViewData.get();
        const auto before = darken(data);
        const double angle = view.mSkyState->mTimeOfDay * glm::two_pi<double>();
        noteSky(data, {-std::sin(angle), std::cos(angle), 0}, view.mSkyState->mTimeOfDay);
        lock.unlock();
        origin(screen, view, light);
        restore(data, before);
        // Earth (the overworld) keeps the vanilla sky, with its aurora on top.
        lock.lock();
        try {
            if (visible && mTextureGroup.get())
                drawAurora(dimensionKey(int(dimension->getDimensionId()), *dimension->mName), screen, *mTextureGroup.get(),
                           view.mSkyState.get().mTimeOfDay, std::int64_t(static_cast<Level&>(mLevel).getTime()), solarTicks(dimension->mLevel));
        } catch (const std::exception& error) {
            visible = false;
            logger().error("Aurora failed: {}", error.what());
        }
        return;
    }
    try {
        auto& data = const_cast<ViewRenderObject&>(view).mViewData.get();
        const auto& skyState = view.mSkyState.get();
        const auto& sky = *planet.body->sky;
        const double timeOfDay = skyState.mTimeOfDay;
        const double dayDegrees = timeOfDay * 360;
        const auto toSun = planetSkySun(*planet.system, sky, dayDegrees).value_or(glm::dvec3(0, 1, 0));
        if (sky.air) {
            // Bodies with air: the vanilla sky gradient in the planet's colours (atmosphere "day",
            // "night", "haze" and "glow"), without the vanilla sun, moon and stars.
            const auto& air = *sky.air;
            const double day = std::clamp(std::cos(timeOfDay * glm::two_pi<double>()) * 2 + 0.5, 0.0, 1.0);
            const auto zenith = glm::mix(air.night, air.day, day);
            data.mSkyColor = tint(zenith, 1);
            data.mSkyZenithColor = tint(zenith, 1);
            data.mSkyHorizonColor = tint(glm::mix(zenith, air.haze * day, 0.5), 1);
            // Mars.getSunriseColor: a blue glow while the sun is within 0.4 of the horizon.
            const double height = std::cos(timeOfDay * glm::two_pi<double>());
            const double t = height / 0.4 * 0.5 + 0.5;
            const double fade = std::abs(height) > 0.4 ? 0 : 1 - (1 - std::sin(t * glm::pi<double>())) * 0.99;
            data.mSunriseColor = tint(air.glow, 1, float(fade));
            const auto before = darken(data);
            noteSky(data, toSun, timeOfDay);
            const bool objects = data.mDrawSkyObjects;
            data.mDrawSkyObjects = false;
            lock.unlock();
            origin(screen, view, light);
            lock.lock();
            data.mDrawSkyObjects = objects;
            restore(data, before);
        }
        if (mTextureGroup.get()) {
            drawPlanetSky(planet, screen, *mTextureGroup.get(), dayDegrees, double(static_cast<Level&>(mLevel).getTime()), toSun.y);
            drawAurora(*dimension->mName, screen, *mTextureGroup.get(), timeOfDay, std::int64_t(static_cast<Level&>(mLevel).getTime()),
                       solarTicks(dimension->mLevel));
        }
    } catch (const std::exception& error) {
        visible = false;
        logger().error("Planet sky failed: {}", error.what());
    }
}

bool installWorldPass() {
    {
        std::scoped_lock lock(stateMutex);
        textureRoot = ll::mod::NativeMod::current()->getModDir() / "cosmos" / "textures";
        // The solar system is the usual first stop; start its atlas now.
        if (!universe().systems.empty()) artFor(universe().systems.front());
    }
    installShipView();
    if (PlanetSkyPass::hook() != 0) logger().warn("Planet skies unavailable: could not hook the sky pass");
    return WorldPass::hook() == 0;
}
bool removeWorldPass() {
    PlanetSkyPass::unhook();
    removeShipView();
    return WorldPass::unhook();
}

std::uint64_t resetSpaceSession() {
    std::scoped_lock lock(stateMutex);
    resetWorld();
    // EventBus may already have copied listeners for delivery on another thread.
    return ++currentSession;
}

void toggleSpace(std::uint64_t session) {
    std::scoped_lock lock(stateMutex);
    if (session != currentSession) return;
    visible = !visible;
    logger().info("Space rendering {}", visible ? "visible" : "hidden");
}

void leaveWorld(std::uint64_t session) {
    std::scoped_lock lock(stateMutex);
    if (session == currentSession) resetWorld();
    clearShipView();
}
}
