#include "rendering/textures/RingTexture.h"

#include <algorithm>
#include <cmath>
#include <glm/matrix.hpp>

namespace cosmos::rings {
namespace {
constexpr int width = 2048, height = 32, levels = 12; // Keep in step with shaders/rings.hlsli.
}

std::vector<float> shaderNumbers(Ring const& ring, atlas::RingProfile const& profile, glm::dmat3 const& frame, glm::dvec3 light, double planetHalf) {
    const auto plan = dust::plan(ring);
    const auto local = light * frame; // Transposed: world to ring.
    std::vector<float> out{float(std::min(profile.strip.size(), std::size_t(width))), float(ring.inner), float(ring.outer)};
    const auto add = [&](glm::dvec3 v) {
        for (int i = 0; i < 3; ++i) out.push_back(float(v[i]));
    };
    for (int axis = 0; axis < 3; ++axis) add(frame[axis]);
    add(local);
    out.push_back(float(planetHalf));
    out.push_back(ring.particles ? float(ring.particles->height) : 1);
    out.push_back(plan.first.back() > 0 ? float(plan.reach.back()) : 0);
    for (const double reach : plan.reach) out.push_back(float(reach));
    for (std::size_t t = 0; t < plan.tau.size(); ++t) out.push_back(plan.first[t + 1] - plan.first[t] < 3 ? 0.0f : float(plan.tau[t]));
    out.push_back(float(dust::strictness(profile)));
    return out;
}

ShaderTexture shaderTexture(atlas::RingProfile const& profile, std::vector<float> const& numbers) {
    ShaderTexture out(width, height);
    std::vector<glm::vec4> row = profile.strip;
    row.resize(std::min(row.size(), std::size_t(width)));
    for (int level = 0; level < levels && !row.empty(); ++level) {
        const auto byte = [](float x) { return std::uint8_t(std::clamp(x, 0.0f, 1.0f) * 255 + 0.5f); };
        for (std::size_t x = 0; x < row.size(); ++x) {
            out.put(int(x), level, byte(row[x].r), byte(row[x].g), byte(row[x].b));
            out.put(int(x), levels + level, byte(row[x].a), 0, 0);
        }
        // Past the last level the smallest one repeats.
        if (row.size() > 1) {
            for (std::size_t x = 0; x < row.size() / 2; ++x) row[x] = (row[x * 2] + row[x * 2 + 1]) * 0.5f;
            row.resize(row.size() / 2);
        }
    }
    out.describe("CHRING", numbers);
    return out;
}

glm::vec2 shaderUv(Ring const& ring, glm::dvec3 point) { return glm::vec2(glm::dvec2(point.x, point.z) / (2 * ring.outer) + 0.5); }
glm::vec4 shaderColor(float lit, int scaleCode) { return {lit, colorByte(scaleCode >> 8), colorByte(scaleCode & 255), 1}; }
}
