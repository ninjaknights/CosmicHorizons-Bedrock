#pragma once
// Cosmic Horizons' aurora (AuroraRenderer, aurora.vsh, aurora.fsh) worked out pixel by pixel, to
// hold our port against.
#include "weather/Aurora.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace auroratest {
using namespace cosmos;
using glm::dvec2, glm::dvec3;
inline constexpr int W = 640, H = 400;
constexpr double tau = 6.283185307179586;
inline double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }
inline double smoothstep(double a, double b, double v) {
    const double t = clamp01((v - a) / (b - a));
    return t * t * (3 - 2 * t);
}
inline double fract(double v) { return v - std::floor(v); }
inline double hash(int seed) {
    auto s = std::uint32_t(seed);
    s = (s << 13) ^ s;
    s = s * (s * s * 15731u + 789221u) + 1376312589u;
    return float(std::int32_t(s & 0x7fffffffu)) / float(0x7fffffff);
}
struct Camera {
    dvec3 ahead, right, up;
    double zoom;
    Camera(double yaw, double pitch, double fov) {
        ahead = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
        right = glm::normalize(glm::cross(ahead, dvec3(0, 1, 0)));
        up = glm::cross(right, ahead);
        zoom = H / 2.0 / std::tan(fov / 2);
    }
    dvec3 ray(int x, int y) const { return glm::normalize(ahead * zoom + right * (x + .5 - W / 2.0) - up * (y + .5 - H / 2.0)); }
};
using Picture = std::vector<dvec3>;

inline double cellHash(double cell, double salt) { return fract(std::sin(cell * 12.9898 + salt) * 43758.5453); }
inline double cellBlink(double cell, double salt, double phase) {
    return 1 - 0.8 * smoothstep(0.6, 0.97, std::sin(phase * (1 + std::floor(cellHash(cell, salt) * 3)) + cellHash(cell + 17, salt) * tau));
}

// AuroraRenderer, aurora.vsh and aurora.fsh as they are.
inline Picture reference(AuroraWeather const& colors, double seconds, Camera const& camera) {
    Picture out(W * H, dvec3(0));
    const double fadeEnd = aurora::fadeEnd, altitude = std::min(600.0, fadeEnd * .28), reach = std::sqrt(fadeEnd * fadeEnd - altitude * altitude);
    const int pillars = std::clamp(int(std::ceil(reach * 2 / 32)), 48, 140);
    const double waveK = tau / reach, sizeX = altitude * .6, thickness = altitude * .06;
    const double s = seconds + 8 * std::sin(seconds * .04);
    const auto phase = [&](double speed) { return std::fmod(s * speed, tau); };
    const dvec2 ray(phase(.07), phase(.1));
    for (int id = 0; id < 8; ++id) {
        double roll[10];
        for (int i = 0; i < 10; ++i) roll[i] = hash(id * 16 + i);
        const bool lead = id < 2;
        const double heading = id == 0 ? .6 : id == 1 ? 1.8 : .6 + (roll[0] - .5) * 1.8, cosH = std::cos(heading), sinH = std::sin(heading);
        const double offset = (roll[1] - .5) * (lead ? .3 : 1.5) * reach, center = (roll[2] - .5) * (lead ? .2 : .6) * reach,
                     span = (lead ? .75 + .15 * roll[3] : .4 + .5 * roll[3]) * reach, bend = (roll[4] - .5) * .6, amp = .6 + .5 * roll[5], freq = .7 + .4 * roll[6],
                     speed = 1 + std::floor(roll[7] * 1.99), height = (.6 + .7 * roll[8]) * sizeX, lift = (roll[9] - .5) * .5 * sizeX, seed = float(roll[0] * tau), // A float, as in Java: the blinking hashes it.
                    
                     curtainK = waveK * freq, slopeGain = amp * freq * tau, bias = seed * 37, extraBase = (roll[3] - .5) * .3,
                     activity = .65 + .35 * std::sin(phase(.04) + roll[9] * tau);
        for (int p = 0; p < pillars; ++p) {
            const double pos = (p + .5) / pillars * 2 - 1, spacing = 2 * span / pillars, along = center + pos * span, frac = pos * span / reach;
            const double a1 = along * curtainK * .8 + phase(.01) * speed + seed, a2 = along * curtainK * 1.7 + phase(.014) * speed + seed * 1.7,
                         a3 = along * curtainK * 3.3 + phase(.018) * speed + seed * 2.3;
            const double sway = (bend * frac * frac + amp * (std::sin(a1) * .14 + std::sin(a2) * .045 + std::sin(a3) * .012)) * reach;
            const double slope = 2 * bend * frac + slopeGain * (std::cos(a1) * .112 + std::cos(a2) * .0765 + std::cos(a3) * .0396);
            const double rise = (std::sin(along * curtainK * 1.3 + phase(.028) * speed + seed * 1.5) * .2 + std::sin(along * curtainK * 2.9 - phase(.044) * speed + seed * 2.5) * .08) * sizeX;
            const dvec2 d(cosH, sinH), n(-sinH, cosH), xz = d * along + n * (offset + sway);
            const dvec3 middle(xz.x, lift + rise + altitude, xz.y);
            const double env = 1 - smoothstep(.45, 1, std::abs(pos)), waveMul = .75 + .25 * std::sin(along * waveK * 1.9 + phase(.04) * speed + seed * 2);
            const double cell = (p + .5) / 6, base = std::floor(cell);
            const double blink = glm::mix(cellBlink(base, bias, phase(.09)), cellBlink(base + 1, bias, phase(.09)), smoothstep(0, 1, fract(cell)));
            const double brightness = waveMul * env * activity * blink;
            if (brightness < .004) continue;
            const double slopeNorm = 1 / std::sqrt(1 + slope * slope);
            const dvec2 t = glm::normalize(d + n * slope);
            const dvec3 X(t.x, 0, t.y), Z(-t.y, 0, t.x);
            const double halfLen = .5 * 1.7 * spacing / slopeNorm, halfDepth = thickness / 2, tall = height * (.5 + .5 * env);
            const double tip = std::clamp(.78 + .22 * std::sin(along * waveK * 2.6 + phase(.02) + seed * 3) + .1 * std::sin(along * waveK * 5.3 - phase(.028) + seed), .55, 1.0);
            const double extra = extraBase + .08 * std::sin(along * waveK * 1.4 + phase(.04) + seed);
            const dvec3 from(glm::dot(-middle, X), -middle.y, glm::dot(-middle, Z)), half(halfLen, tall / 2, halfDepth);
            // Screen bounds.
            int x0 = W, x1 = -1, y0 = H, y1 = -1;
            bool behind = false;
            for (int i = 0; i < 8; ++i) {
                const dvec3 c = middle + X * (i & 1 ? halfLen : -halfLen) + Z * (i & 2 ? halfDepth : -halfDepth) + dvec3(0, i & 4 ? tall / 2 : -tall / 2, 0);
                const double z = glm::dot(c, camera.ahead);
                if (z < 1) {
                    behind = true;
                    continue;
                }
                const double x = W / 2.0 + glm::dot(c, camera.right) / z * camera.zoom, y = H / 2.0 - glm::dot(c, camera.up) / z * camera.zoom;
                x0 = std::min(x0, int(std::clamp(x, -1.0, W + 1.0))), x1 = std::max(x1, int(std::clamp(x, -1.0, W + 1.0)));
                y0 = std::min(y0, int(std::clamp(y, -1.0, H + 1.0))), y1 = std::max(y1, int(std::clamp(y, -1.0, H + 1.0)));
            }
            if (behind && x1 < 0) continue;
            if (behind) x0 = y0 = 0, x1 = W - 1, y1 = H - 1;
            for (int y = std::max(y0, 0); y <= std::min(y1, H - 1); ++y)
                for (int x = std::max(x0, 0); x <= std::min(x1, W - 1); ++x) {
                    const dvec3 r = camera.ray(x, y), local(glm::dot(r, X), r.y, glm::dot(r, Z));
                    const dvec3 low = (-half - from) / local, high = (half - from) / local, a = glm::min(low, high), b = glm::max(low, high);
                    const double enter = std::max({a.x, a.y, a.z, 0.0}), leave = std::min({b.x, b.y, b.z});
                    if (leave <= enter) continue;
                    const double mid = (enter + leave) / 2, farFade = 1 - smoothstep(fadeEnd * .35, fadeEnd, mid);
                    const double fade = farFade * farFade * smoothstep(sizeX * .15, sizeX * .45, mid);
                    const dvec3 hit = from + local * mid;
                    const double fromTop = clamp01(.5 - hit.y / tall);
                    const dvec2 cross(hit.x / halfLen, hit.z / halfDepth);
                    const double soft = clamp01(1 - glm::dot(cross, cross));
                    dvec2 e = cross * cross;
                    e *= e, e *= e;
                    const double edge = std::max(clamp01(1 - e.x - e.y), soft * .18), at = along + bias + hit.x * slopeNorm;
                    const double streak = clamp01(.5 + .28 * std::sin(at * .105 + ray.x) + .2 * std::sin(at * .19 - ray.y) + .12 * std::sin(at * .43 + ray.x * 2));
                    const double rayTip = std::clamp(tip + .22 * (streak - .5), .35, 1.0), below = std::max(rayTip - fromTop, 0.0);
                    const double density = glm::mix(fromTop * fromTop * fromTop, 1.0, colors.gradient) * (1 - clamp01((fromTop - rayTip) * 12)) * edge * (1 + 1.5 * std::exp(-below * 14)) *
                                           (.88 + .12 * std::sin(fromTop * 10 + ray.x * 3)) * (.35 + .65 * streak * streak) * (leave - enter) * .03;
                    const double alpha = density / (1 + density);
                    if (alpha < .002) continue;
                    const double c = clamp01(fromTop + extra);
                    const dvec3 color = c < .4 ? glm::mix(colors.top, colors.upper, c / .4) : c < .7 ? glm::mix(colors.upper, colors.mid, (c - .4) / .3) : glm::mix(colors.mid, colors.bottom, (c - .7) / .3);
                    out[y * W + x] += color * (1.2 / 1.3 * alpha * fade * brightness);
                }
        }
    }
    return out;
}
}
