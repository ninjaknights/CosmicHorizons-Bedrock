// Colour formulas after Cosmic Horizons (CC BY-NC-SA 4.0, (c) GHO__ST): include/color/temperature.glsl,
// core/universe/star/star.fsh and include/universe/black_hole/accretion_disk.glsl.
#include "rendering/lighting/Temperature.h"

#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <glm/exponential.hpp>

namespace cosmos {
BlackBody BlackBody::approximate() {
    // Tanner Helland's fit of the Planckian locus, sampled at the strip's 535 positions.
    std::vector<glm::dvec3> strip(535);
    for (std::size_t i = 0; i < strip.size(); ++i) {
        const double t = (coolestKelvin + (hottestKelvin - coolestKelvin) * double(i) / double(strip.size() - 1)) / 100;
        double r = t <= 66 ? 255 : 329.698727446 * std::pow(t - 60, -0.1332047592);
        double g = t <= 66 ? 99.4708025861 * std::log(t) - 161.1195681661 : 288.1221695283 * std::pow(t - 60, -0.0755148492);
        double b = t >= 66 ? 255 : t <= 19 ? 0 : 138.5177312231 * std::log(t - 10) - 305.0447927307;
        strip[i] = glm::clamp(glm::dvec3(r, g, b) / 255.0, 0.0, 1.0);
    }
    return BlackBody(std::move(strip));
}

glm::dvec3 BlackBody::operator()(double x) const {
    if (texels.empty()) return glm::dvec3(1);
    const double position = std::clamp(x, 0.0, 1.0) * double(texels.size()) - 0.5;
    const auto low = std::size_t(std::clamp(std::floor(position), 0.0, double(texels.size() - 1)));
    const auto high = std::min(low + 1, texels.size() - 1);
    return glm::mix(texels[low], texels[high], std::clamp(position - double(low), 0.0, 1.0));
}

double temperatureNormalized(double kelvin) { return std::clamp((kelvin - coolestKelvin) / (hottestKelvin - coolestKelvin), 0.0, 1.0); }

double temperatureBias(double kelvin) {
    const double middle = (coolestKelvin + hottestKelvin) / 2;
    return (kelvin - middle) / (hottestKelvin - middle);
}

StarColors starColors(BlackBody const& gradient, double kelvin) {
    const double t = temperatureNormalized(kelvin);
    return {glm::sqrt(gradient(t)), glm::sqrt(glm::dvec3(1, 1, 0.9)), glm::sqrt(gradient(t + temperatureBias(kelvin) * 0.2))};
}

DiscColors discColors(BlackBody const& gradient, double kelvin) {
    const double t = temperatureNormalized(kelvin);
    // sampleBlackBody(coolness) reads the strip at 1 - coolness; the shader passes 1 - t and 1 - t - 2 * bias.
    glm::dvec3 middle = gradient(t);
    glm::dvec3 inner = middle * 5.0;
    middle *= middle * 1.2;
    glm::dvec3 outer = gradient(t + temperatureBias(kelvin) * 2);
    outer = outer * outer * outer * outer * outer * outer * outer;
    const double brightness = 0.45 + (0.8 - 0.45) * t * 5; // GLSL mix does not clamp its weight.
    DiscColors colors{glm::sqrt(inner), glm::sqrt(middle), glm::sqrt(outer) * brightness, {}};
    colors.bloom = colors.outer;
    return colors;
}
}
