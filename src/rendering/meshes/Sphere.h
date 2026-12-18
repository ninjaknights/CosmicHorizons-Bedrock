#pragma once

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <vector>

namespace cosmos {
struct Vertex {
    glm::vec3 position;
    glm::vec2 uv;
    float brightness;
};

// Outward-facing triangle list. Independent UV endpoints keep the seam local.
std::vector<Vertex> makeProofSphere();
}
