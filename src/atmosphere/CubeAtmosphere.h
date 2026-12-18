#pragma once
#include "rendering/meshes/SpaceMeshes.h"
#include "universe/Universe.h"

#include <glm/mat3x3.hpp>
#include <glm/vec3.hpp>
#include <vector>

namespace cosmos {
struct HazeSample {
    glm::vec3 color; // Normalized so the brightest channel is 1.
    float alpha;
};

// Single-scattering estimate for one view ray through a cube-shaped atmosphere.
// Coordinates are in the planet's local frame, scaled so the outer shell spans [-0.5, 0.5]^3.
// Height is measured as distance to the inner (planet) box, so the haze follows faces and edges.
HazeSample scatterThroughShell(glm::dvec3 origin, glm::dvec3 direction, double innerHalf,
                               glm::dvec3 sunDirection, Atmosphere const& air);

// Appends the camera-side shell faces of `body`'s atmosphere at `center`, lit from `light`, one
// ray march per grid vertex. Positions are camera-relative and multiplied by `scale`, like the
// rest of the scene; `white` is the UV of a white texel.
void appendAtmosphere(std::vector<SceneVertex>& out, Body const& body, glm::dvec3 center, glm::dmat3 const& rotation,
                      glm::dvec3 light, glm::dvec3 camera, double scale, int grid, glm::vec2 white);
}
