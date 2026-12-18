#include "rendering/meshes/Sphere.h"

#include <algorithm>
#include <cmath>
#include <glm/geometric.hpp>
#include <numbers>

namespace cosmos {
std::vector<Vertex> makeProofSphere() {
    constexpr int slices = 32;
    constexpr int stacks = 16;
    const auto light = glm::normalize(glm::vec3(-0.5f, 0.7f, -1.0f));
    auto vertex = [&](int column, int row) {
        const float u = float(column) / slices;
        const float v = float(row) / stacks;
        const float phi = (column == slices ? 0.0f : u) * 2 * std::numbers::pi_v<float>;
        const float theta = v * std::numbers::pi_v<float>;
        const float ring = row == 0 || row == stacks ? 0.0f : std::sin(theta);
        const glm::vec3 normal(ring * std::cos(phi), std::cos(theta), ring * std::sin(phi));
        return Vertex{normal, {u, v}, 0.35f + 0.65f * std::max(0.0f, glm::dot(normal, light))};
    };
    std::vector<Vertex> vertices;
    vertices.reserve(6 * slices * (stacks - 1));
    for (int row = 0; row < stacks; ++row) {
        for (int col = 0; col < slices; ++col) {
            const auto a = vertex(col, row);
            const auto b = vertex(col + 1, row);
            const auto c = vertex(col + 1, row + 1);
            const auto d = vertex(col, row + 1);
            if (row != 0) vertices.insert(vertices.end(), {a, b, d});
            if (row != stacks - 1) vertices.insert(vertices.end(), {b, c, d});
        }
    }
    return vertices;
}
}
