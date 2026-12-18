#pragma once
#include "rendering/meshes/SpaceMeshes.h"

#include <array>
#include <cstdint>
#include <glm/mat3x3.hpp>
#include <glm/mat4x4.hpp>
#include <vector>

// The dust of a planet's ring near the camera, after the Cosmic Horizons ring particles
// (RingLodTiers.java, RingParticleField.java, RingParticleRenderer.java and ring/particle.vsh).
// Every ring has a fixed number of particles; each belongs to a window that tiles the ring, and is
// drawn in whichever copy of its window the camera is nearest to.
namespace cosmos::dust {
inline constexpr int tierCount = 5, shearBuckets = 32;

// Five size classes; larger dust is seen from farther away.
struct Plan {
    std::array<double, tierCount> reach{}, edgeScale{}, radialWindow{}, tangentWindow{};
    std::array<double, tierCount> tau{}; // Optical depth of each class, which the ring sheet makes room for.
    std::array<int, tierCount> radialCells{}, tangentCells{};
    std::array<int, tierCount + 1> first{};
    std::array<bool, tierCount> tilesRadially{};
    std::array<double, shearBuckets> shearRates{}; // Inner dust orbits faster.
};
Plan plan(Ring const& ring);

// ringParticleStrictness: 0 for rings that are mostly clear, 1 for dense ones.
double strictness(atlas::RingProfile const& profile);

struct Scene {
    Ring const& ring;
    atlas::RingProfile const& profile;
    atlas::Layout const& layout;
    atlas::Cell texture;       // The particle's six faces (see atlas::particleUv).
    glm::dvec3 mean;           // Their average colour.
    glm::dvec3 center, camera; // World positions, in blocks.
    glm::dmat3 frame;          // Ring to world.
    glm::dvec3 light;
    double planetHalf, ticks, scale; // Scale: render units per block.
    CameraView const* view;    // Leaves out what the camera cannot see, when known.
};

// Adds opaque camera-relative triangles and returns how many particles they are. `lit` is how much
// sunlight reaches the ring past other bodies.
std::size_t append(std::vector<SceneVertex>& out, Scene const& scene, double lit);
}
