// Port of the Cosmic Horizons accretion disc (CC BY-NC-SA 4.0, (c) GHO__ST):
// include/universe/black_hole/accretion_disk.glsl and include/math/sdf.glsl.
#include "rendering/textures/AccretionDisc.h"

#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

namespace cosmos::disc {
namespace {
constexpr double innerEdge = 0.12;

// In single precision, as on the graphics card: the rounding is part of the pattern.
float hash(float cell) {
    const float x = cell * cell * 3.2f;
    return x - std::floor(x);
}

double valueNoise(glm::dvec2 p) {
    const glm::dvec2 cell = glm::floor(p);
    glm::dvec2 w = p - cell;
    w *= w * (3.0 - 2.0 * w);
    const float base = float(cell.x) + float(cell.y) * 37.4f;
    const double top = glm::mix(double(hash(base)), double(hash(base + 1)), w.x);
    return glm::mix(top, glm::mix(double(hash(base + 37.4f)), double(hash(base + 38.4f)), w.x), w.y) * 2 - 1;
}
}

double volume(Accretion const& accretion) { return accretion.scale * 1.5 + 1; }
double unit(Accretion const& accretion, double edge) { return edge / (2 * volume(accretion)); }

double super16(glm::dvec3 p) {
    p *= p, p *= p, p *= p, p *= p;
    return std::sqrt(std::sqrt(std::sqrt(std::sqrt(p.x + p.y + p.z))));
}

glm::dvec3 color(glm::dvec2 position, Accretion const& accretion, DiscColors const& colors, double spin) {
    if (super16(glm::dvec3(position.x, 0, position.y)) <= horizon) return glm::dvec3(0);
    return pattern(position, accretion, colors, spin);
}

glm::dvec3 pattern(glm::dvec2 position, Accretion const& accretion, DiscColors const& colors, double spin) {
    // Pixel art: snapped to a 0.02 grid at half scale, then measured with the super-16 norm.
    glm::dvec2 p = glm::round(position * 50.0) / 100.0;
    const double flat = glm::length(p);
    if (flat < 1e-9) return glm::dvec3(0);
    p = p / flat * super16(glm::dvec3(p, 0));
    const double r = glm::length(p);
    double radial = (r - innerEdge) / (1 - innerEdge) / accretion.scale;
    // The shader keeps the turn in [0, pi) and takes the positive sine.
    const double angle = std::fmod(std::fmod(spin - r * accretion.twist, glm::pi<double>()) + glm::pi<double>(), glm::pi<double>());
    const double c = std::cos(angle), s = std::sqrt(std::max(0.0, 1 - c * c));
    // GLSL v * mat2(c, s, -s, c) = (c v.x + s v.y, -s v.x + c v.y).
    radial += valueNoise(glm::dvec2(c * p.x + s * p.y, -s * p.x + c * p.y) * 15.0) * 0.35 + 0.2;
    radial = std::max(radial, 0.0);
    if (radial > 1) return glm::dvec3(0);
    const glm::dvec3 band = glm::mix(colors.inner, colors.outer, std::round(radial));
    return glm::mix(band, colors.middle, 1 - std::abs(radial * 2 - 1));
}

double turned(Accretion const& accretion, double ticks) { return std::fmod(ticks / 20 * accretion.speed * 0.8, glm::two_pi<double>()); }
}
