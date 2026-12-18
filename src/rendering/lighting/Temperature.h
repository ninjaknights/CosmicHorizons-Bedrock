#pragma once
#include <glm/vec3.hpp>
#include <vector>

namespace cosmos {
// Black-body colour gradient of Cosmic Horizons (textures/universe/misc/temperature.png, a 535 x 1
// strip from 700 K on the left to 30,000 K on the right), sampled with linear filtering.
class BlackBody {
    std::vector<glm::dvec3> texels; // 0..1 per channel.

public:
    BlackBody() = default;
    explicit BlackBody(std::vector<glm::dvec3> strip) : texels(std::move(strip)) {}
    // A computed stand-in used when the strip is missing.
    static BlackBody approximate();
    bool empty() const { return texels.empty(); }
    // x in 0..1 across the strip (clamped).
    glm::dvec3 operator()(double x) const;
};

inline constexpr double coolestKelvin = 700, hottestKelvin = 30000;
double temperatureNormalized(double kelvin); // 0 at 700 K, 1 at 30,000 K.
double temperatureBias(double kelvin);       // -1 at 700 K, 0 halfway, 1 at 30,000 K.

// Colours of a TEMP star (star.fsh with temperature.json): rim, core and halo after the shader's square root.
struct StarColors {
    glm::dvec3 rim, core, halo;
};
StarColors starColors(BlackBody const& gradient, double kelvin);

// Colours of a temperature-driven accretion disc (accretion_disk.glsl, resolveDiskColors).
// May exceed 1; the additive pass saturates them.
struct DiscColors {
    glm::dvec3 inner, middle, outer, bloom;
};
DiscColors discColors(BlackBody const& gradient, double kelvin);
}
