// Port of the Cosmic Horizons ring particles (CC BY-NC-SA 4.0, (c) GHO__ST); see RingDust.h.
#include "rendering/meshes/RingDust.h"
#include "rendering/meshes/CubeFaces.h"

#include <algorithm>
#include <cmath>
#include <execution>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/matrix.hpp>
#include <numeric>

namespace cosmos::dust {
namespace {
// RingLodTiers. The shape edge is the same for every particle: the size steps are the classes.
constexpr double sizeRatio[tierCount] = {10 / 24.0, 16 / 24.0, 20 / 24.0, 22 / 24.0, 1};
constexpr double tauWeight[tierCount] = {0.13, 0.25, 0.29, 0.30, 0.013};
constexpr double reachShare[tierCount] = {0.05, 0.085, 0.17, 0.33, 1};
constexpr double farTierMinSize = 40, targetTau = 1.8, minReach = 6, reachPerEdge = 521, shapeEdge = 0.0361, meanProjectedArea = 1.5;
constexpr double shearGain = 2.5, shearMinSpeed = 0.25;
constexpr int maxParticles = 4'000'000;
// RingParticleRenderer
constexpr double orbitRate = 1 / 30000.0; // Radians per tick.
constexpr double driftLoopTicks = 60 * 20;
// lod.glsl and particle.vsh
constexpr double pixelFloor = 0.0058, pixelZeroLow = 0.0003, pixelZeroHigh = 0.0006;
constexpr double fadeStart = 0.15, haloWeight = 0.03, haloSize = 0.6, haloReach = 0.6;
constexpr double detailLow = 0.014, detailHigh = 0.060, texturedDetail = 0.05, flatShrink = 0.8;
constexpr double tierDrift[tierCount] = {0.6, 0.5, 0.4, 0.3, 0.2};
// particle.fsh
constexpr double ambient = 0.07, shadeFloor = 0.45, shadeStrength = 0.45, flatShade = 0.3;

constexpr int presetCount = 32;
constexpr int chunk = 2048;

double smoothstep(double a, double b, double x) {
    const double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}
double fract(double x) { return x - std::floor(x); }

std::uint32_t hash32(std::uint32_t bits) {
    bits = (bits ^ (bits >> 16)) * 0x7feb352du;
    bits = (bits ^ (bits >> 15)) * 0x846ca68bu;
    return bits ^ (bits >> 16);
}
double unit(std::uint32_t bits) { return double(bits >> 8) / 16777216.0; }
std::uint32_t next(std::uint32_t& state) { return hash32(state += 0x9e3779b9u); }
double random(std::uint32_t& state) { return unit(next(state)); }

double super32(glm::dvec2 p) {
    p = glm::abs(p);
    const double longest = std::max(p.x, p.y);
    if (longest < 1e-9) return 0;
    double r = std::min(p.x, p.y) / longest;
    if (r < 0.8) return longest; // The corner adds less than one part in 40,000.
    r *= r, r *= r, r *= r, r *= r, r *= r;
    return longest * std::pow(1 + r, 1 / 32.0);
}

// A lap around a square outline of half-width `radius`, its corners rounded as the ring's are.
glm::dvec2 outline(double lap, double radius) {
    const double at = fract(lap) * 8;
    const glm::dvec2 p = at < 2 ? glm::dvec2(at - 1, 1) : at < 4 ? glm::dvec2(1, 3 - at) : at < 6 ? glm::dvec2(5 - at, -1) : glm::dvec2(-1, at - 7);
    return p * (radius / super32(p));
}
double lapOf(double x, double z) {
    const double longest = std::max({std::abs(x), std::abs(z), 1e-9});
    const double u = x / longest, v = z / longest;
    return (std::abs(z) >= std::abs(x) ? (z > 0 ? u + 1 : 5 - u) : (x > 0 ? 3 - v : v + 7)) / 8;
}

double keepProbability(double edge) {
    const double area = edge >= pixelFloor ? 1 : (edge / pixelFloor) * (edge / pixelFloor);
    return area * smoothstep(pixelZeroLow, pixelZeroHigh, edge);
}
double keepScale(double probability, double thin) {
    const double ramped = std::clamp((probability - thin) / std::max(0.25 * probability, 1e-5), 0.0, 1.0);
    return glm::mix(ramped, 1.0, smoothstep(0.6, 1.0, probability));
}

// The size that makes dust cover as much as the ring strip's alpha says.
double gate(double alpha, double strict) {
    const double need = std::clamp(-std::log(1 - std::min(alpha, 0.999)) * 0.45 / 1.8, 0.0, 1.0) * smoothstep(0.03, 0.07, alpha);
    const double loose = 0.5 - std::sin(std::asin(std::clamp(1 - 2 * std::sqrt(need), -1.0, 1.0)) / 3);
    return glm::mix(loose, smoothstep(0.08, 0.35, alpha), strict);
}

// The shadow of a ball as wide as the planet (include/universe/planet/shadow.glsl).
double planetShadow(glm::dvec3 point, glm::dvec3 light, double edge, double pixel) {
    auto toLight = light - point;
    const double distance = std::max(glm::length(toLight), 1e-6);
    toLight /= distance;
    const double closest = glm::dot(point, toLight) / edge;
    const double miss = glm::length(point / edge - toLight * closest);
    const double chord = std::sqrt(std::max(0.25 - miss * miss, 0.0));
    if (-closest + chord < 0 || -closest - chord > distance / edge) return 1;
    const double penumbra = std::max(0.1, pixel / edge * 2);
    return 1 - (1 - smoothstep(0.5 - penumbra, 0.5, miss)) * 0.8;
}

// Vertex colours stop at 1, before the texture darkens them. Dimming all channels alike keeps the hue.
glm::vec4 vertexColor(glm::dvec3 color) { return glm::vec4(glm::vec3(color / std::max({color.r, color.g, color.b, 1.0})), 1); }

// 32 tumbling orientations shared by all particles.
std::array<glm::dmat3, presetCount> orientations(double ticks) {
    std::array<glm::dmat3, presetCount> out;
    const double seconds = ticks / 20;
    for (int i = 0; i < presetCount; ++i) {
        std::uint32_t state = hash32(std::uint32_t(i) + 1337);
        const auto axis = [&] {
            const double y = random(state) * 2 - 1, phi = random(state) * glm::two_pi<double>(), r = std::sqrt(1 - y * y);
            return glm::dvec3(r * std::cos(phi), y, r * std::sin(phi));
        };
        const auto spinAxis = axis(), restAxis = axis();
        const double rate = (0.12 + random(state) * 0.4) * (next(state) & 1 ? 1 : -1);
        const double phase = random(state) * glm::two_pi<double>(), rest = random(state) * glm::two_pi<double>();
        out[std::size_t(i)] = glm::dmat3(glm::rotate(glm::dmat4(1), std::fmod(seconds * rate, glm::two_pi<double>()) + phase, spinAxis)) *
                              glm::dmat3(glm::rotate(glm::dmat4(1), rest, restAxis));
    }
    return out;
}
}

Plan plan(Ring const& ring) {
    Plan p;
    if (!ring.particles || ring.particles->count <= 0 || ring.particles->size <= 0) return p;
    const auto& dust = *ring.particles;
    const double width = ring.outer - ring.inner, middle = (ring.inner + ring.outer) / 2;
    // RingLayer.lodDistance: no farther than where dust is still worth drawing.
    const double farReach = std::max(std::min(dust.lod, dust.size * 0.05 * 1.6 / 0.0004), 1.0);
    std::array<double, tierCount> each{}, wanted{};
    double weights = 0, total = 0;
    for (std::size_t t = 0; t < tierCount; ++t) {
        p.edgeScale[t] = sizeRatio[t];
        p.reach[t] = std::max(std::min(farReach, reachPerEdge * dust.size * shapeEdge) * reachShare[t], minReach);
        if (t > 0) p.reach[t] = std::max(p.reach[t], p.reach[t - 1]);
        p.radialWindow[t] = std::max(std::min(2 * p.reach[t], width), 1.0);
        p.tangentWindow[t] = 2 * p.reach[t];
        p.tilesRadially[t] = width > 2 * p.reach[t];
        const double perimeter = 8 * middle, segments = std::max(1.0, std::round(perimeter / p.tangentWindow[t]));
        const double edge = dust.size * sizeRatio[t] * shapeEdge;
        each[t] = meanProjectedArea * edge * edge / std::max(p.radialWindow[t] * perimeter / segments, 1.0);
        weights += t + 1 == tierCount && dust.size < farTierMinSize ? 0 : tauWeight[t];
    }
    for (std::size_t t = 0; t < tierCount; ++t) {
        const double weight = t + 1 == tierCount && dust.size < farTierMinSize ? 0 : tauWeight[t];
        total += wanted[t] = targetTau * weight / weights / each[t];
    }
    const double squeeze = std::min(1.0, std::clamp(dust.count, tierCount * 2, maxParticles) / std::max(total, 1.0));
    int running = 0;
    for (std::size_t t = 0; t < tierCount; ++t) {
        const int count = std::max(2, int(std::lround(wanted[t] * squeeze)));
        p.radialCells[t] = std::clamp(int(std::lround(std::sqrt(count * p.radialWindow[t] / p.tangentWindow[t]))), 1, count);
        p.tangentCells[t] = std::max(1, count / p.radialCells[t]);
        p.first[t] = running;
        running += p.radialCells[t] * p.tangentCells[t];
        p.tau[t] = p.radialCells[t] * p.tangentCells[t] * each[t];
    }
    p.first[tierCount] = running;
    for (int b = 0; b < shearBuckets; ++b) {
        const double radius = std::max(ring.inner + (b + 0.5) / shearBuckets * width, 1.0);
        p.shearRates[std::size_t(b)] = std::max(shearMinSpeed, 1 + shearGain * (std::sqrt(middle / radius) - 1)) * middle / radius;
    }
    return p;
}

double strictness(atlas::RingProfile const& profile) { return smoothstep(0.1, 0.25, profile.meanAlpha); }

std::size_t append(std::vector<SceneVertex>& out, Scene const& s, double lit) {
    if (!s.ring.particles) return 0;
    const auto& dust = *s.ring.particles;
    const auto p = plan(s.ring);
    if (p.first[tierCount] <= 0) return 0;
    const auto toRing = glm::transpose(s.frame);
    const auto camera = toRing * (s.camera - s.center), light = toRing * (s.light - s.center);
    const double cameraRadius = super32({camera.x, camera.z}), width = s.ring.outer - s.ring.inner;
    // Small dust reaches least, so the classes out of reach are the first few.
    int firstTier = 0;
    for (; firstTier < tierCount; ++firstTier) {
        const double reach = p.reach[std::size_t(firstTier)] * 1.05;
        if (std::abs(camera.y) <= reach + dust.height * haloReach + 1 && cameraRadius <= s.ring.outer + reach && cameraRadius >= s.ring.inner - reach) break;
    }
    if (firstTier == tierCount) return 0;

    const double cameraLap = lapOf(camera.x, camera.z);
    const double turns = s.ticks * orbitRate / glm::two_pi<double>(), drift = s.ticks / driftLoopTicks * glm::two_pi<double>();
    std::array<double, shearBuckets> phases;
    for (std::size_t b = 0; b < shearBuckets; ++b) phases[b] = fract(turns * p.shearRates[b]);
    const auto turned = orientations(s.ticks);
    const double strict = strictness(s.profile);
    const double zoom = s.view ? std::abs(s.view->projection[1][1]) : 1.43;
    const glm::dmat4 project = s.view ? s.view->projection * s.view->view * glm::dmat4(s.frame) : glm::dmat4(1);
    // The scene is drawn small, so the camera's near plane can reach many blocks out and cut dust
    // open. Dust keeps its place and size on screen but is drawn deeper, always past that plane.
    const double nearest = s.view ? nearPlane(*s.view) : 0;
    const double marginX = s.view ? std::abs(s.view->projection[0][0]) : 0;

    const auto one = [&](std::uint32_t id, std::size_t tier, std::vector<SceneVertex>& to) {
        const double reach = p.reach[tier];
        const auto local = int(id) - p.first[tier];
        const int across = p.radialCells[tier];
        std::uint32_t state = hash32(id ^ 0x68e31da4u);
        const double jitterRadial = random(state), jitterTangent = random(state), jitterY = random(state), jitterDistance = random(state),
                     jitterY2 = random(state), jitterHalo = random(state), jitterHaloY = random(state);
        const std::uint32_t driftSeed = next(state);

        // The copy of this particle's window nearest the camera, across the ring and along it.
        const double base = (local % across + 0.28 + 0.44 * jitterRadial) * (p.radialWindow[tier] / across);
        const double shift = p.tilesRadially[tier] ? std::floor((cameraRadius - s.ring.inner - base) / p.radialWindow[tier] + 0.5) : 0;
        const double radius = s.ring.inner + base + shift * p.radialWindow[tier];
        if (radius < s.ring.inner || radius > s.ring.outer || std::abs(radius - cameraRadius) > reach) return false;
        const double fraction = (radius - s.ring.inner) / width;
        const double phase = phases[std::size_t(std::clamp(fraction, 0.0, 0.9999) * shearBuckets)];
        const double perimeter = 8 * radius, segments = std::max(1.0, std::floor(perimeter / p.tangentWindow[tier] + 0.5));
        const double along = (local / across + 0.28 + 0.44 * jitterTangent) / p.tangentCells[tier];
        const double orbit = along / segments + fract(phase - cameraLap);
        const double copy = std::floor(orbit * segments + 0.5);
        const double windowHalf = 0.5 * perimeter / segments, arc = std::abs(orbit - copy / segments) * perimeter;
        const double rim = std::min(radius - s.ring.inner, s.ring.outer - radius);
        if (arc >= windowHalf || rim <= 0) return false;
        const auto ringPoint = outline((along - copy) / segments + phase, radius);
        const bool halo = jitterHalo < haloWeight;
        const double height = halo ? 2 * haloReach * dust.height / glm::pi<double>() * std::asin(std::clamp(2 * jitterHaloY - 1, -1.0, 1.0))
                                   : (jitterY + jitterY2 - 1) * dust.height * 0.5;
        const double tierEdge = dust.size * p.edgeScale[tier] * 0.05;
        glm::dvec3 at(ringPoint.x - camera.x, height - camera.y, ringPoint.y - camera.z);
        if (glm::length(at) * 0.97 > reach + 1.8 * tierDrift[tier] * tierEdge) return false;

        double scale = s.scale;
        if (s.view) {
            const double margin = dust.size * 0.05 + 2 * tierEdge;
            const auto clip = project * glm::dvec4(at, 1);
            if (clip.w < -margin || std::abs(clip.x) > clip.w + margin * (marginX + 1) || std::abs(clip.y) > clip.w + margin * (zoom + 1)) return false;
            if (clip.w <= tierEdge) return false;
            scale = std::hypot(s.scale, 2 * nearest / clip.w);
        }
        const auto tint = s.profile.sharp(fraction);
        const double open = gate(tint.a, strict);
        if (open <= 0.01) return false;

        const glm::dvec3 wander(double((driftSeed >> 12) & 255), double((driftSeed >> 20) & 255), double((driftSeed >> 2) & 255));
        at += tierDrift[tier] * tierEdge * glm::sin(drift + wander * (glm::two_pi<double>() / 256));
        const double distance = std::max(glm::length(at), 1e-3), judged = distance * (0.97 + 0.06 * jitterDistance);
        const double edge = dust.size * p.edgeScale[tier] * shapeEdge, reachOfCube = glm::root_three<double>() / 2 * edge;
        const double onScreen = edge * zoom / distance;
        double size = 1 - smoothstep(fadeStart * reach, reach, judged);
        size *= 1 - smoothstep(0.85, 1.0, arc / windowHalf);
        size *= smoothstep(0.0, std::max(dust.size * 0.1, 1e-4), rim);
        if (halo) size *= haloSize;
        // Below a fixed size on screen dust thins out instead of shrinking.
        size *= keepScale(keepProbability(onScreen), unit(hash32(id * 747796405u + 2891336453u)));
        size *= smoothstep(6.9 * reachOfCube, 17.3 * reachOfCube, distance); // And none right at the eye.
        size *= open;
        if (size <= 0.01) return false;
        size = size * size * (3 - 2 * size);
        const double drawn = edge * size * std::max(1.0, pixelFloor / std::max(onScreen, 1e-6));

        const auto& turn = turned[next(state) % presetCount];
        const double shadeJitter = 0.85 + 0.3 * random(state);
        const double luminance = glm::dot(glm::dvec3(tint), glm::dvec3(0.299, 0.587, 0.114));
        const glm::dvec3 hue = luminance > 1e-4 ? glm::dvec3(tint) / luminance : glm::dvec3(1);
        const double low = 1 - smoothstep(0.02, 0.15, tint.a);
        const double shadow = std::pow(planetShadow(camera + at, light, s.planetHalf * 2, dust.size * 0.03) * glm::mix(0.2, 1.0, lit), 1.6);
        const glm::dvec3 color = hue * (std::max(luminance, 0.25 * low) * shadeJitter * shadow);
        const auto place = [&](glm::dvec3 point) { return glm::vec3(s.frame * point * scale); };
        const auto toLight = glm::normalize(light - camera - at);
        const double detail = smoothstep(detailLow, detailHigh, onScreen);

        if (detail < texturedDetail) {
            // A flat square facing the camera, lit from one side.
            const auto ahead = at / distance;
            const auto right = glm::normalize(glm::cross(std::abs(ahead.y) < 0.999 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0), ahead));
            const auto up = glm::cross(ahead, right);
            double half = drawn / 2;
            if (detail <= 0) {
                const auto spread = [&](glm::dvec3 axis) {
                    return std::abs(glm::dot(turn[0], axis)) + std::abs(glm::dot(turn[1], axis)) + std::abs(glm::dot(turn[2], axis));
                };
                half *= std::max(spread(right), spread(up)) * 1.04 * flatShrink;
            }
            const int tile = int(hash32(id ^ 0x2f6b1c93u) % 6);
            SceneVertex corner[4];
            constexpr double xs[] = {-1, -1, 1, 1}, ys[] = {-1, 1, 1, -1};
            for (int c = 0; c < 4; ++c) {
                const double light = (1 + ambient) * (1 + flatShade * (xs[c] * glm::dot(toLight, right) + ys[c] * glm::dot(toLight, up)));
                corner[c] = {place(at + (right * xs[c] + up * ys[c]) * half),
                             detail > 0 ? atlas::particleUv(s.layout, s.texture, tile, {xs[c] / 2 + 0.5, ys[c] / 2 + 0.5}, 1)
                                        : atlas::uv(s.layout, s.layout.white, {0.5, 0.5}),
                             vertexColor((detail > 0 ? color : color * s.mean) * light)};
            }
            for (int c : {0, 1, 2, 0, 2, 3}) to.push_back(corner[c]);
            return true;
        }
        const int coarse = onScreen > 0.05 ? 0 : 1;
        for (std::size_t f = 0; f < cubeFaces.size(); ++f) {
            const auto& face = cubeFaces[f];
            if (glm::dot(turn * face.normal, at + turn * face.normal * (drawn / 2)) >= 0) continue;
            const int axis = int(f) / 2;
            const bool negative = f % 2 == 1;
            const int tile = (axis == 2 ? 0 : axis == 0 ? 2 : 4) + negative;
            SceneVertex corner[4];
            constexpr double us[] = {0, 1, 1, 0}, vs[] = {0, 0, 1, 1};
            for (int c = 0; c < 4; ++c) {
                const auto point = cubePoint(face, us[c], vs[c]) / 2.0;
                glm::dvec2 uv = axis == 2 ? glm::dvec2(point.x + 0.5, point.y + 0.5) : axis == 0 ? glm::dvec2(0.5 - point.z, point.y + 0.5) : glm::dvec2(point.x + 0.5, 0.5 - point.z);
                if (negative) uv.x = 1 - uv.x;
                // Shaded as a ball: half-Lambert, evened out so a cloud is as bright as the sheet.
                const double wrapped = std::clamp(glm::dot(turn * glm::normalize(point), toLight) * 0.5 + 0.5, 0.0, 1.0);
                const double cube = glm::mix(1.0, glm::mix(1.0, shadeFloor + 2 * (1 - shadeFloor) * wrapped, shadeStrength), detail);
                corner[c] = {place(at + turn * point * drawn), atlas::particleUv(s.layout, s.texture, tile, uv, coarse), vertexColor(color * (ambient + cube))};
            }
            for (int c : {0, 1, 2, 0, 2, 3}) to.push_back(corner[c]);
        }
        return true;
    };

    // A few nanoseconds each, but there are tens of thousands: shared between cores.
    const int begin = p.first[std::size_t(firstTier)], end = p.first[tierCount];
    static thread_local std::vector<std::vector<SceneVertex>> parts;
    std::vector<int> jobs(std::size_t((end - begin + chunk - 1) / chunk));
    std::vector<std::size_t> counts(jobs.size());
    std::iota(jobs.begin(), jobs.end(), 0);
    if (parts.size() < jobs.size()) parts.resize(jobs.size());
    auto& shared = parts;
    std::for_each(std::execution::par, jobs.begin(), jobs.end(), [&](int job) {
        auto& to = shared[std::size_t(job)];
        to.clear();
        std::size_t tier = std::size_t(firstTier);
        for (int id = begin + job * chunk, last = std::min(end, id + chunk); id < last; ++id) {
            while (id >= p.first[tier + 1]) ++tier;
            // A class with no weight is planned as two lone dots.
            if (p.first[tier + 1] - p.first[tier] < 3) continue;
            counts[std::size_t(job)] += one(std::uint32_t(id), tier, to);
        }
    });
    for (std::size_t job = 0; job < jobs.size(); ++job) out.insert(out.end(), shared[job].begin(), shared[job].end());
    return std::accumulate(counts.begin(), counts.end(), std::size_t(0));
}
}
