// Port of the Cosmic Horizons cloud bake (CC BY-NC-SA 4.0, (c) GHO__ST): program/planet/cloud_bake.fsh,
// include/universe/planet/cloud/atlas.glsl and the baked branch of cloud.vsh.
#include "rendering/textures/CloudTexture.h"

#include <algorithm>
#include <cmath>
#include <execution>
#include <glm/gtc/constants.hpp>
#include <glm/vec3.hpp>
#include <numeric>

namespace cosmos::clouds {
namespace {
// Keep in step with shaders/clouds.hlsli.
constexpr int face = 512, farFace = 128, farX = 3 * face;
constexpr double gutter = 2;
constexpr double ringPerClock = 1.2 / 1.5; // MORPH_Z_RATE / KEYFRAME_Z_CELLS.

// cloudTexelToDirection: the gutter holds what lies past the face's edge.
glm::dvec3 direction(int f, double x, double y, int size) {
    const double s = std::tan(((x - gutter) / (size - 2 * gutter) * 2 - 1) * glm::quarter_pi<double>());
    const double t = std::tan(((y - gutter) / (size - 2 * gutter) * 2 - 1) * glm::quarter_pi<double>());
    switch (f) {
    case 0: return {1, t, s};
    case 1: return {-1, t, s};
    case 2: return {s, 1, t};
    case 3: return {s, -1, t};
    case 4: return {s, t, 1};
    default: return {s, t, -1};
    }
}
double wrap(double x) { return x - std::floor(x); }
}

ShaderTexture bake(Lattice const& lattice, Clouds const& clouds) {
    ShaderTexture out(2048, 1024);
    for (const auto [size, left] : {std::pair{face, 0}, std::pair{farFace, farX}}) {
        std::vector<int> rows(std::size_t(2 * size));
        std::iota(rows.begin(), rows.end(), 0);
        std::for_each(std::execution::par, rows.begin(), rows.end(), [&, size = size, left = left](int y) {
            for (int x = 0; x < 3 * size; ++x) {
                const auto toward = direction(y / size * 3 + x / size, x % size + 0.5, y % size + 0.5, size);
                std::uint8_t keyframes[3];
                for (int k = 0; k < 3; ++k) keyframes[k] = std::uint8_t(std::lround(shape(lattice, toward, clouds, size / 512.0, k) * 255));
                out.put(left + x, y, keyframes[0], keyframes[1], keyframes[2]);
            }
        });
    }
    out.describe("CHCLDS", {float(clouds.density), clouds.speed * clouds.morph != 0 ? 1.0f : 0.0f, float(clouds.color.r), float(clouds.color.g),
                            float(clouds.color.b), float(clouds.color.a)});
    return out;
}

glm::vec2 shaderUv(int f, glm::dvec2 local) {
    return glm::vec2((glm::dvec2(f % 4, f / 4) + 0.25 + local * 0.5) / glm::dvec2(4, 2));
}

glm::vec4 shaderColor(Clouds const& clouds, double ticks, float shade) {
    const int spin = int(wrap(ticks * clouds.speed * 0.02 / glm::two_pi<double>()) * 65536) & 65535;
    const int ring = int(wrap(ticks * clouds.speed * clouds.morph * ringPerClock / 3) * 256) & 255;
    return {shade, colorByte(spin >> 8), colorByte(spin & 255), colorByte(ring)};
}
}
