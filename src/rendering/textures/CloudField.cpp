// Port of the Cosmic Horizons cloud bake (CC BY-NC-SA 4.0, (c) GHO__ST):
// include/universe/planet/cloud/{params,lattice,bake_field,baked_density}.glsl.
#include "rendering/textures/CloudField.h"

#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/mat3x3.hpp>

namespace cosmos::clouds {
namespace {
constexpr double frequency = 1.15;
constexpr double minWeight = 0.02;
constexpr double spreadFactor = 0.1853;
constexpr double warpStrength = 0.7;
constexpr double warpSecondScale = 1.3;
constexpr double shapeBias = 0.012;
constexpr double morphRate = 1.2, keyframeCells = 1.5; // MORPH_Z_RATE, KEYFRAME_Z_CELLS.
constexpr double bakeFadeStart = 130, bakeFadeEnd = 290;
constexpr double referenceSpread = 0.1143;

// GLSL mat3 constructors are column-major.
glm::dmat3 columns(double a, double b, double c, double d, double e, double f, double g, double h, double i) {
    return glm::dmat3(glm::dvec3(a, b, c), glm::dvec3(d, e, f), glm::dvec3(g, h, i));
}
const glm::dmat3 map1 = columns(0.0497040, 1.8256650, -0.8151540, 1.8643280, -0.3369210, -0.6409090, -0.7223640, -0.7439290, -1.7101930);
const glm::dmat3 map2 = columns(1.8358288, -3.3101583, -1.2932808, -3.3276295, -1.0900808, -1.9335462, 1.2476407, 1.9633057, -3.2540482);
const glm::dmat3 map3 = columns(1.0576609, -0.4433136, 7.9173725, 5.9835801, -5.1969180, -1.0903207, 5.2036666, 6.0659297, -0.3554979);
const glm::dmat3 map4 = columns(-12.7087579, -4.3486015, 8.6934971, -8.9827969, -0.2139975, -13.2387198, 3.7143961, -15.3962303, -2.2714372);
const glm::dmat3 map5 = columns(24.1114916, -17.2382284, 12.0614377, 1.6478350, 19.8363474, 25.0560199, -20.9742702, -18.2582263, 15.8340636);
constexpr glm::dvec3 shift1{31.1, 17.5, 4.7}, shift2{-32.484178, -18.082930, 65.194086}, shift3{-45.926892, -99.592202, -12.928389},
    shift4{-49.612727, 237.414112, -32.778374}, shift5{293.520465, 382.703283, -147.321618};

double weight(double base, double baseFrequency, double octaveScale, double fadeScale) {
    const double fade = std::clamp((bakeFadeEnd * fadeScale - baseFrequency * octaveScale) / ((bakeFadeEnd - bakeFadeStart) * fadeScale), 0.0, 1.0);
    const double w = base * fade;
    return w < minWeight ? 0 : w;
}
}

glm::dvec2 Lattice::noise(glm::dvec3 point) const {
    const glm::dvec3 corner = glm::mod(glm::floor(point), 256.0);
    glm::dvec3 blend = glm::fract(point);
    blend *= blend * (3.0 - 2.0 * blend);
    const int x = int(std::fmod(corner.x + 37 * corner.z, 256.0)), y = int(std::fmod(corner.y + 128 * corner.z, 256.0));
    const auto at = [&](int i, int j) { return texels[std::size_t((j & 255) * 256 + (i & 255))]; };
    const glm::dvec4 slices = glm::mix(glm::mix(at(x, y), at(x + 1, y), blend.x), glm::mix(at(x, y + 1), at(x + 1, y + 1), blend.x), blend.y);
    return glm::mix(glm::dvec2(slices.r, slices.b), glm::dvec2(slices.g, slices.a), blend.z);
}

double shape(Lattice const& lattice, glm::dvec3 direction, Clouds const& clouds, double fadeScale, int keyframe) {
    if (lattice.empty()) return 0;
    // cloudOctaves(size, fadeScale)
    const double baseFrequency = 4.0 / std::max(clouds.size, 0.001) * frequency;
    const double w1 = weight(0.55, baseFrequency, 2, fadeScale), w2 = weight(0.3025, baseFrequency, 4, fadeScale),
                 w3 = weight(0.1664, baseFrequency, 8, fadeScale), w4 = weight(0.0915, baseFrequency, 16, fadeScale),
                 w5 = weight(0.0503, baseFrequency, 32, fadeScale);
    const double sum = 1 + w1 + w2 + w3 + w4 + w5;
    const double squares = 1 + w1 * w1 + w2 * w2 + w3 * w3 + w4 * w4 + w5 * w5;
    const double contrast = std::clamp(referenceSpread * sum / (spreadFactor * std::sqrt(squares)), 0.6, 1.6);

    // bakedCloudShape. The morph slides the field a little and walks through the lattice along z.
    const double clock = keyframe * keyframeCells / morphRate;
    const glm::dvec3 slide(clock * 0.07, clock * 0.04, 0), walk(0, 0, keyframe * keyframeCells);
    glm::dvec3 p = glm::normalize(direction) * baseFrequency;
    p.x *= 1 / (1 + clouds.wind * 3);
    const glm::dvec3 warpPos = p * 0.55 + slide * 0.55 + glm::dvec3(clock * 0.30, 0, clock * 0.10);
    const glm::dvec2 warpFirst = lattice.noise(warpPos);
    const double warpSecond = lattice.noise(warpPos * warpSecondScale + glm::dvec3(5.3, 1.7, 9.1)).x;
    p += slide + (glm::dvec3(warpFirst, warpSecond) - 0.5) * warpStrength;
    double shape = lattice.noise(p + walk).x;
    if (w1 > 0) shape += lattice.noise(map1 * p + shift1 + walk).x * w1;
    if (w2 > 0) shape += lattice.noise(map2 * p + shift2 + walk * 2.0).x * w2;
    if (w3 > 0) shape += lattice.noise(map3 * p + shift3 + walk * 2.0).x * w3;
    if (w4 > 0) shape += lattice.noise(map4 * p + shift4 + walk * 3.0).x * w4;
    if (w5 > 0) shape += lattice.noise(map5 * p + shift5 + walk * 3.0).x * w5;
    return std::clamp(0.5 + (shape / sum - 0.5) * contrast - shapeBias, 0.0, 1.0);
}

double density(Lattice const& lattice, glm::dvec3 direction, Clouds const& clouds, double fadeScale) {
    const double t = std::clamp((shape(lattice, direction, clouds, fadeScale) - clouds.density) / 0.07, 0.0, 1.0);
    const double cover = std::pow(t * t * (3 - 2 * t), 1.3);
    return std::floor(cover * 8) / 8;
}
}
