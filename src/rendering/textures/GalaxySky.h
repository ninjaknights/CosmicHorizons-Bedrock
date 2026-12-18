#pragma once
#include "universe/Universe.h"

#include <glm/mat3x3.hpp>
#include <glm/vec3.hpp>

namespace cosmos::sky {
// A Cosmic Horizons CLASSIC galaxy skybox, ready to sample.
struct Galaxy {
    float seed;
    glm::vec3 core, middle, edge;
    glm::vec3 start;        // Where the march starts.
    glm::dmat3 skyToModel;  // World direction to galaxy space.
};
// Generated skyboxes with seed 0 keep the default colours; presets bring their own (see Skybox).
// Generated skyboxes with other seeds would derive colours from the seed; none ship, so that path
// is not ported.
Galaxy prepare(Skybox const& sky);

// Color of the skybox seen along a world direction, in 0..1 display values. A port of its bake
// shader (galaxy.fsh with field, noise, palette and stars). Float arithmetic mirrors the GLSL so
// the noise hashes behave the same way.
glm::vec3 color(glm::dvec3 direction, Galaxy const& galaxy);
}
