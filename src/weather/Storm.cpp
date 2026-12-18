#include "weather/Storm.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace cosmos::storm {
namespace {
// StormType: funnels, width, height, speed, life, flash, churn, damage, scour, debris, bolts, spin, pull, base.
constexpr Type types[] = {
    {1, 12.0f, 70.0f, 0.12f, 1500, 0.0f, 0.5f, 1.0f, 12, 10, 0, 1.8f, 0.8f, 0.42f},
    {1, 26.0f, 170.0f, 0.16f, 2800, 0.12f, 0.6f, 3.0f, 48, 28, 0, 1.0f, 1.3f, 0.46f},
    {3, 18.0f, 160.0f, 0.15f, 3600, 0.55f, 0.55f, 3.0f, 45, 12, 40, 1.2f, 1.1f, 0.44f},
};
constexpr int variantFunnels[] = {5, 3, 3};
constexpr float minSink = 3, sinkShare = 0.4f;
// StormLife
constexpr float maxDelay = 700, maxEarly = 600, stub = 0.16f;
// StormLayout
constexpr double layoutMin = 70, layoutMax = 110, breath = 0.12, angleRate = 0.0012, breathRate = 0.0021, sway = 0.15,
                 swayRate = 0.0043, jitter = 0.25;
// StormShape
constexpr float minRadius = 4, coneTop = 1.25f, conePower = 1.25f, thickness = 1.25f, topGrow = 3, growPower = 2, minReach = 0.55f,
                minBody = 0.8f;

double smootherstep(double x) {
    x = std::clamp(x, 0.0, 1.0);
    return x * x * x * (x * (x * 6 - 15) + 10);
}
}

float Type::sink() const { return std::max(minSink, float(foot()) * sinkShare); }

Type const& type(Kind kind) { return types[int(kind)]; }

int rollVariant(float roll) { return roll < 0.5f ? 0 : roll < 0.8f ? 1 : 2; }

int funnelCount(Kind kind, int variant) {
    if (kind != Kind::Thunder) return type(kind).funnels;
    return variantFunnels[std::clamp(variant, 0, 2)];
}

Kind funnelKind(Kind kind, int variant, int index) {
    if (kind != Kind::Thunder) return kind;
    if (variant == 0) return Kind::Twister;
    if (variant == 1) return index == 0 ? Kind::Tornado : Kind::Twister;
    return Kind::Tornado;
}

float unit(int id, int index, int salt) {
    std::int32_t h = std::int32_t(std::uint32_t(id) * 73856093u ^ std::uint32_t(index) * 19349663u ^ std::uint32_t(salt) * 83492791u);
    std::uint32_t u = std::uint32_t(h);
    u ^= u >> 15;
    u *= 0x2c1b3c6du;
    u ^= u >> 12;
    u *= 0x297a2d39u;
    u ^= u >> 15;
    return float(u & 0xFFFFFF) / float(0x1000000);
}

double smooth(double x) {
    x = std::clamp(x, 0.0, 1.0);
    return x * x * (3 - 2 * x);
}

Life lifeAt(double tick, std::int64_t start, std::int64_t end, int id, int index, int total) {
    const double delay = total == 1 ? 0 : unit(id, index, 1) * maxDelay;
    const double early = total == 1 ? 0 : unit(id, index, 2) * maxEarly;
    const double rise = std::clamp((tick - double(start) - delay) / appearTicks, 0.0, 1.0);
    const double fall = std::clamp((double(end) - tick - early) / leaveTicks, 0.0, 1.0);
    const double reach = std::min(stub + (1 - stub) * smootherstep(rise), smootherstep(fall));
    const double body = std::min(smooth(rise / 0.9) * 0.7 + 0.3, smooth(fall / 0.6) * 0.7 + 0.3);
    const double fade = smooth(rise * 8) * smooth(fall * 3);
    return {float(reach), float(body), float(fade)};
}

glm::dvec2 layout(int total, int index, double age, int id) {
    if (total == 1) return {0, 0};
    constexpr double tau = glm::two_pi<double>();
    const double baseRadius = layoutMin + (layoutMax - layoutMin) * unit(id, index, 3);
    const double direction = unit(id, 0, 4) < 0.5 ? -1.0 : 1.0;
    const double phase = unit(id, 0, 6) * tau + tau * index / total + (unit(id, index, 13) - 0.5) * jitter * tau / total;
    const double breathPhase = unit(id, index, 7) * tau;
    const double swayPhase = unit(id, index, 8) * tau;
    const double rate = breathRate * (0.5 + unit(id, index, 9));
    const double angle = phase + direction * angleRate * age + std::sin(age * swayRate + swayPhase) * sway;
    const double r = baseRadius * (1 + std::sin(age * rate + breathPhase) * breath);
    return {std::cos(angle) * r, std::sin(angle) * r};
}

float radius(Type const& t, float h, float reach, float body) {
    const float cone = t.base + (coneTop - t.base) * std::pow(h, conePower);
    const float flare = thickness * (1 + topGrow * std::pow(h, growPower));
    const float gather = minReach + (1 - minReach) * reach;
    const float fullness = minBody + (1 - minBody) * body;
    return std::max(cone * flare * gather * fullness * t.width, minRadius);
}
}
