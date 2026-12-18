#include "rendering/meshes/Sphere.h"

#include <cmath>
#include <glm/geometric.hpp>
#include <iostream>

int main() {
    const auto mesh = cosmos::makeProofSphere();
    if (mesh.size() != 960 * 3) return 1;
    for (size_t i = 0; i < mesh.size(); i += 3) {
        const auto& a = mesh[i].position;
        const auto& b = mesh[i + 1].position;
        const auto& c = mesh[i + 2].position;
        if (!(glm::dot(a, glm::cross(b - a, c - a)) > 0)) return 2;
        for (size_t j = i; j < i + 3; ++j) {
            const auto& v = mesh[j];
            if (!(std::abs(glm::length(v.position) - 1) < 0.00001f)) return 3;
            if (!(v.uv.x >= 0 && v.uv.x <= 1 && v.uv.y >= 0 && v.uv.y <= 1)) return 4;
            if (std::abs(v.uv.x - mesh[i].uv.x) > 1.f / 32) return 5;
        }
    }
    std::cout << "960 outward, nondegenerate triangles with unit radius and local UVs\n";
}
