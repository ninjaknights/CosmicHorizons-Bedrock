#pragma once
#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <glm/vec3.hpp>

namespace cosmos {
// Cosmic Horizons planet textures are cube nets on a 4x2 grid, drawn as seen from outside:
// the bottom row holds the four side faces going east (+X, -Z, -X, +Z), the top row holds the
// north cap (column 1, its bottom edge against -Z) and the south cap (column 2, its top edge
// against -Z's bottom edge). The empty corners are never sampled. Edge matching on the Earth,
// Mars and Moon textures confirms all twelve seams of this fold.
struct NetPoint {
    int column = 0, row = 1;
    double s = 0, t = 0;           // Across and down the cell, 0..1.
    glm::dvec3 tangent, bitangent; // Directions of increasing s and t on the cube (unit).
};

// The net cell and position for a point on or toward the cube's surface.
inline NetPoint netPoint(glm::dvec3 p) {
    p /= std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)}); // Onto the cube surface.
    // Neighbouring faces compute a shared edge point with different rounding; snapping it makes
    // both faces sample exactly the same texel there.
    p = glm::round(p * 1e9) / 1e9;
    const glm::dvec3 a = glm::abs(p);
    NetPoint n;
    if (a.x >= a.y && a.x >= a.z) {
        n.column = p.x > 0 ? 0 : 2;
        n.s = (1 + (p.x > 0 ? -p.z : p.z)) / 2, n.t = (1 - p.y) / 2;
        n.tangent = {0, 0, p.x > 0 ? -1.0 : 1.0}, n.bitangent = {0, -1, 0};
    } else if (a.y >= a.z) {
        n.column = p.y > 0 ? 1 : 2, n.row = 0;
        n.s = (1 - p.x) / 2, n.t = p.y > 0 ? (1 - p.z) / 2 : (1 + p.z) / 2;
        n.tangent = {-1, 0, 0}, n.bitangent = {0, 0, p.y > 0 ? -1.0 : 1.0};
    } else {
        n.column = p.z < 0 ? 1 : 3;
        n.s = (1 + (p.z < 0 ? -p.x : p.x)) / 2, n.t = (1 - p.y) / 2;
        n.tangent = {p.z < 0 ? -1.0 : 1.0, 0, 0}, n.bitangent = {0, -1, 0};
    }
    return n;
}
}
