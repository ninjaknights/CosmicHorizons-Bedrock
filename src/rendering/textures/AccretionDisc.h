#pragma once
#include "rendering/lighting/Temperature.h"
#include "universe/Universe.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace cosmos::disc {
// Black hole shader space (view_disc.glsl): the model cube [-0.5, 0.5] spans [-volume, volume],
// with volume = accretion scale * 1.5 + 1.
inline constexpr double horizon = 0.365487995263; // Super-16 radius of the event horizon.
inline constexpr double photonRing = horizon * 0.85;
inline constexpr double bloomStrength = 0.35;

double volume(Accretion const& accretion);
// Blocks per shader unit for a black hole of the given model edge.
double unit(Accretion const& accretion, double edge);

// (x^16 + y^16 + z^16)^(1/16): a cube with softly rounded edges.
double super16(glm::dvec3 p);

// Disc colour at a point of the disc plane (shader units) with the noise turned by `spin`
// radians, after computeDiskColor. Zero outside the disc and inside the horizon.
glm::dvec3 color(glm::dvec2 position, Accretion const& accretion, DiscColors const& colors, double spin = 0);
// The same pattern without the horizon cut-out (the shader's computeDiskColor).
glm::dvec3 pattern(glm::dvec2 position, Accretion const& accretion, DiscColors const& colors, double spin = 0);

// How far the disc pattern has turned at a tick (radians): the shader spins it at speed * 0.8 per second.
double turned(Accretion const& accretion, double ticks);
}
