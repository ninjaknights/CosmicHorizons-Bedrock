#pragma once
#include <array>
#include <glm/vec3.hpp>

namespace cosmos {
// Atlas order +X, -X, +Y, -Y, +Z, -Z. Texture U follows `right`, V follows `down`.
// cross(right, down) == normal, so (0,0) -> (1,0) -> (1,1) winds outward.
struct CubeFace {
    glm::dvec3 normal, right, down;
};
inline constexpr std::array<CubeFace, 6> cubeFaces{{
    {{1, 0, 0}, {0, 0, 1}, {0, -1, 0}},
    {{-1, 0, 0}, {0, 0, -1}, {0, -1, 0}},
    {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},
    {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
    {{0, 0, 1}, {-1, 0, 0}, {0, -1, 0}},
    {{0, 0, -1}, {1, 0, 0}, {0, -1, 0}},
}};

// Point on the unit-half-edge cube ([-1, 1]^3) for face coordinates u, v in [0, 1].
constexpr glm::dvec3 cubePoint(CubeFace const& face, double u, double v) {
    return face.normal + face.right * (2 * u - 1) + face.down * (2 * v - 1);
}
}
