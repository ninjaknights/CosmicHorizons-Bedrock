#include "atmosphere/CubeAtmosphere.h"
#include "rendering/lighting/Wrap.h"
#include "rendering/meshes/CubeFaces.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <glm/geometric.hpp>
#include <glm/matrix.hpp>
#include <optional>

namespace cosmos {
namespace {
constexpr int marchSteps = 5;
constexpr double maskFull = 0.15; // Sun angle (N.L) at which the haze is fully lit.
constexpr double gain = 1.6;

struct Span {
    double enter, exit;
};

// Slab test against an origin-centered cube. `enter` is clamped to 0 when the origin is inside.
std::optional<Span> hitBox(glm::dvec3 origin, glm::dvec3 direction, double half) {
    double enter = -1e300, exit = 1e300;
    for (int axis = 0; axis < 3; ++axis) {
        const double d = direction[axis], o = origin[axis];
        if (std::abs(d) < 1e-12) {
            if (std::abs(o) > half) return std::nullopt;
            continue;
        }
        double a = (-half - o) / d, b = (half - o) / d;
        if (a > b) std::swap(a, b);
        enter = std::max(enter, a);
        exit = std::min(exit, b);
    }
    if (exit < enter || exit <= 0) return std::nullopt;
    return Span{std::max(enter, 0.0), exit};
}

double smoothstep(double edge0, double edge1, double x) {
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}
}

HazeSample scatterThroughShell(glm::dvec3 origin, glm::dvec3 direction, double innerHalf,
                               glm::dvec3 sunDirection, Atmosphere const& air) {
    const auto outer = hitBox(origin, direction, 0.5);
    if (!outer) return {{0, 0, 0}, 0};
    double end = outer->exit;
    if (const auto inner = hitBox(origin, direction, innerHalf)) end = std::min(end, inner->enter);
    const double length = end - outer->enter;
    if (length <= 0) return {{0, 0, 0}, 0};

    // Rayleigh-like: shorter configured wavelengths scatter more, as (400 / lambda)^4.
    glm::dvec3 coefficient;
    for (int c = 0; c < 3; ++c) coefficient[c] = std::pow(400.0 / air.wavelength[c], 4) * air.scatter;

    const double depth = 0.5 - innerHalf;
    const double step = length / marchSteps;
    glm::dvec3 light(0);
    double opticalDepth = 0;
    for (int i = 0; i < marchSteps; ++i) {
        const auto p = origin + direction * (outer->enter + (i + 0.5) * step);
        const double height = std::clamp(glm::length(glm::max(glm::abs(p) - innerHalf, 0.0)) / depth, 0.0, 1.0);
        const double density = std::exp(-height * air.falloff) * (1 - height) * step;
        const double sunlit = smoothstep(-terminatorWrap, maskFull, glm::dot(sunDirection, glm::normalize(p)));
        // Light scattered here is dimmed by everything between it and the camera, plus half its own step.
        light += density * sunlit * glm::exp(-(opticalDepth + density * 0.5) * coefficient);
        opticalDepth += density;
    }
    light *= coefficient * gain;
    const double brightest = std::max({light.r, light.g, light.b});
    if (brightest <= 1e-6) return {{0, 0, 0}, 0};
    return {glm::vec3(light / brightest), float(1 - std::exp(-brightest))};
}

void appendAtmosphere(std::vector<SceneVertex>& out, Body const& body, glm::dvec3 center, glm::dmat3 const& rotation,
                      glm::dvec3 light, glm::dvec3 camera, double scale, int grid, glm::vec2 white) {
    const auto& air = *body.atmosphere;
    const double shellHalf = body.edge / 2 * (1 + air.thickness);
    const double toLocal = 0.5 / shellHalf;
    const auto inverse = glm::transpose(rotation);
    const auto origin = inverse * (camera - center) * toLocal;
    const auto sunLocal = glm::normalize(inverse * (light - center));
    const double innerHalf = 0.5 / (1 + air.thickness);
    const bool inside = glm::all(glm::lessThanEqual(glm::abs(origin), glm::dvec3(0.5)));

    std::vector<SceneVertex> points(std::size_t(grid + 1) * (grid + 1));
    for (const auto& face : cubeFaces) {
        // From outside, only faces turned toward the camera; each view ray then crosses the shell
        // surface once. From inside, every face (the material draws both sides).
        if (!inside && glm::dot(face.normal, origin) <= 0.5) continue;
        for (int j = 0; j <= grid; ++j) {
            for (int i = 0; i <= grid; ++i) {
                const auto q = cubePoint(face, double(i) / grid, double(j) / grid) * 0.5;
                const auto sample = scatterThroughShell(origin, glm::normalize(q - origin), innerHalf, sunLocal, air);
                const auto world = center + rotation * (q / toLocal);
                points[std::size_t(j) * (grid + 1) + i] = {glm::vec3((world - camera) * scale), white,
                                                          glm::vec4(sample.color, sample.alpha)};
            }
        }
        for (int j = 0; j < grid; ++j) {
            for (int i = 0; i < grid; ++i) {
                const auto at = [&](int x, int y) -> SceneVertex const& { return points[std::size_t(y) * (grid + 1) + x]; };
                for (const auto* v : {&at(i, j), &at(i + 1, j), &at(i + 1, j + 1), &at(i, j), &at(i + 1, j + 1), &at(i, j + 1)})
                    out.push_back(*v);
            }
        }
    }
}
}
