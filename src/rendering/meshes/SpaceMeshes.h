#pragma once
#include "rendering/textures/BlackHoleView.h"
#include "rendering/textures/PlanetAtlas.h"
#include "universe/Universe.h"

#include <cstddef>
#include <optional>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <vector>

namespace cosmos {
// Render-space distances, in blocks from the camera, after the scene is compressed.
inline constexpr double sceneRadius = 34;  // Furthest star, planet, ring, atmosphere or glow point.
inline constexpr double skyHalfEdge = 48;  // Opaque backdrop that hides the vanilla sky.
inline constexpr int skyTiles = 6;         // Backdrop tiles per face edge.
inline constexpr std::size_t skyVertexCount = 6 * skyTiles * skyTiles * 6;
inline constexpr double flareDistance = 2;  // Lens flare quads sit this far in front of the camera.

struct SceneVertex {
    glm::vec3 position;
    glm::vec2 uv;
    glm::vec4 color;
};

struct SpaceFrame {
    std::vector<SceneVertex> opaque; // Backdrop, stars, planets, event horizons and ring particles.
    std::vector<SceneVertex> glow;   // Additive: city lights, accretion discs, star and black hole glow, lens flares.
    std::vector<SceneVertex> haze;   // Alpha-blended clouds, atmospheres and rings, farthest body first.
                                     // The blend pass draws both sides, so rings are one-sided.

    // Layers our own shader draws (CameraView says which it can), each between parts of the haze:
    // it goes after the first `after` haze vertices. In drawing order.
    struct ShaderLayer {
        enum Kind { Clouds, Ring } kind;
        std::size_t body, ring, after;
        std::vector<float> numbers; // For the ring's texture (see RingTexture.h).
        std::vector<SceneVertex> vertices;
    };
    std::vector<ShaderLayer> layers;
    std::size_t dust = 0; // Ring particles drawn.
    // With a camera view, the nearest black hole is ray traced from `holeRequest` and drawn last,
    // alpha blended: by the graphics card over its model cube, scaled by holeScale (see
    // HoleTexture.h), or else on the CPU (hole::trace, slow enough to run off the render thread)
    // into an image holeDepth blocks out (see holeQuad). Without a view, a flat disc and glow
    // stand in.
    std::optional<hole::Request> holeRequest;
    double holeDepth = 1, holeScale = 1;

    // Planets close enough for their own full-resolution texture (SurfaceDetail): the caller picks
    // which get one and shades them. Light is a unit direction and camera a position in half-edges,
    // both in the planet's own frame.
    struct DetailCandidate {
        std::size_t body;
        double apparent; // Edge length over distance.
        glm::dvec3 light, camera;
    };
    std::vector<DetailCandidate> detailCandidates;
    // For each planet passed in `detailed`: its surface with UVs into its own texture, drawn opaque
    // instead of its atlas surface and city lights. Colours carry eclipse and ring shadows.
    struct DetailMesh {
        std::size_t body;
        std::vector<SceneVertex> vertices;
    };
    std::vector<DetailMesh> details;
};

// A planet becomes a detail candidate when its apparent size (edge / distance) passes
// detailKeep; callers start a detail texture past detailStart and drop it below detailKeep.
inline constexpr double detailStart = 0.25, detailKeep = 0.15;
inline constexpr std::size_t maxDetails = 2;

// The quad that shows a traced black hole image at `depth` (camera-relative, UVs 0..1 over it).
std::vector<SceneVertex> holeQuad(hole::Image const& image, double depth);

// The camera's matrices, for screen-space effects. Positions are camera-relative.
struct CameraView {
    glm::dmat4 view{1};
    glm::dmat4 projection{1};
    bool shaderHole = false; // The graphics card traces the nearest black hole, horizon included.
    bool shaderRings = false; // It draws the ring sheets too,
    std::vector<std::size_t> shaderClouds; // and the clouds of these bodies, whose field is baked.
    bool flares = true; // Lens flares, which only make sense on a screen.
};
// How far in front of the camera drawing starts, in render units. The scene is drawn small, so in
// large systems this is tens of blocks.
double nearPlane(CameraView const& view);

// Each body is scaled about the camera by its own factor, which keeps its exact direction, shape
// and angular size. Factors are chosen so bodies occupy separate depth slots in true distance
// order, so the depth buffer still resolves which one is in front, and the farthest point of any
// body lands at sceneRadius.
std::vector<double> objectScales(StarSystem const& system, glm::dvec3 camera, double ticks);

// Distance from a body's center that bounds everything drawn for it, in blocks.
double objectReach(StarSystem const& system, std::size_t body);

// Fills `frame` with camera-relative triangles for the system at `ticks` (server game ticks),
// using the system's generated atlas. Lens flares need the camera's matrices. Planets listed in
// `detailed` have a detail texture ready. Reuses the vectors' capacity.
void buildSpaceFrame(StarSystem const& system, atlas::GeneratedAtlas const& art, glm::dvec3 camera, double ticks,
                     SpaceFrame& frame, CameraView const* view = nullptr, std::vector<std::size_t> const* detailed = nullptr);

// A planet's own sky (Cosmic Horizons SkyRenderer), seen from the surface. Bodies keep their
// angular size but are drawn close (skyBodyDistance); nothing writes depth, so the terrain drawn
// after the sky covers them. Fills frame.opaque with the skybox (to draw alpha blended),
// frame.glow with star glows (additive), then frame.haze with the bodies, farthest first.
inline constexpr double skyBodyDistance = 16, skyBoxHalfEdge = 20;
struct PlanetSkyView {
    PlanetSky const* sky = nullptr;
    double dayDegrees = 0; // Time of day * 360, 0 at noon.
    double dayTime = 0;    // World time in ticks, for phases.
    float boxAlpha = 1;    // How much of the skybox shows.
};
void buildPlanetSky(StarSystem const& system, atlas::GeneratedAtlas const& art, PlanetSkyView const& view, SpaceFrame& frame);
// Direction from the camera toward the sky's sun (the first star among its bodies), or nullopt.
std::optional<glm::dvec3> planetSkySun(StarSystem const& system, PlanetSky const& sky, double dayDegrees);
// Cosmic Horizons fadeAlpha: how much of the skybox shows for a sun this high (y of its direction).
float skyboxFade(SkyFade fade, double sunHeight);
}
