#pragma once
#include "universe/Universe.h"

#include <cstdint>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <vector>

namespace cosmos::clouds {
// The 256 x 256 RGBA lattice Cosmic Horizons bakes its cloud noise from
// (textures/universe/misc/cloud_lattice.png). Point (x, y, z) sits at texel (x + 37 z, y + 128 z);
// g and a hold slice z + 1 of r and b.
struct Lattice {
    std::vector<glm::dvec4> texels; // 0..1, row-major, 256 x 256.
    bool empty() const { return texels.size() != 256 * 256; }
    glm::dvec2 noise(glm::dvec3 point) const;
};

// The cloud field at a direction from the planet's center before the density threshold, 0..1, at one
// of the three keyframes the clouds fade between as they change shape. `fadeScale` is the width of
// the face being baked over 512 texels.
double shape(Lattice const& lattice, glm::dvec3 direction, Clouds const& clouds, double fadeScale, int keyframe = 0);

// Cloud cover (0..1, in eighths) at a direction from the planet's center, after bake_field.glsl
// and baked_density.glsl at the first keyframe.
double density(Lattice const& lattice, glm::dvec3 direction, Clouds const& clouds, double fadeScale);
}
