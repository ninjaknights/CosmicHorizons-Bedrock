#include "weather/Meteor.h"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#include <stb_image.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>

namespace cosmos::meteor {
namespace {
double fract(double x) { return x - std::floor(x); }

// flame.gsh hash, hashPos and pulse.
double hash(double seed) {
    seed = fract(seed * 0.1031);
    seed *= seed + 33.33;
    seed *= seed + seed;
    return fract(seed);
}
double hashPos(glm::dvec3 p) {
    p = glm::dvec3(fract(p.x * 0.1031), fract(p.y * 0.1030), fract(p.z * 0.0973));
    p += glm::dot(p, glm::dvec3(p.y, p.x, p.z) + 33.33);
    return fract((p.x + p.y) * p.z);
}
double pulse(double phase) { return 1 - std::abs(fract(phase * 0.5) * 2 - 1); }

// shock.fsh flameRamp.
glm::vec4 ramp(double intensity) {
    const glm::vec4 none(0), outer(1.0f, 0.2f, 0.0f, 1.0f), middle(1.0f, 1.0f, 0.0f, 1.0f), inner(1.2f, 1.2f, 1.2f, 1.0f);
    if (intensity <= 0.01) return none;
    if (intensity < 1.0) return glm::mix(none, outer, float(intensity));
    if (intensity < 2.5) return glm::mix(outer, middle, float((intensity - 1.0) / 1.5));
    if (intensity < 4.0) return glm::mix(middle, inner, float((intensity - 2.5) / 1.5));
    return inner;
}

SceneVertex vertex(glm::dvec3 p, glm::vec2 uv, glm::vec4 color) { return {glm::vec3(p), uv, color}; }
}

std::string typeName(int material, int tier) {
    static const char* names[materials] = {"carbon", "iron", "stone"};
    return std::string(names[std::clamp(material, 0, materials - 1)]) + "_meteor_" + std::to_string(std::clamp(tier, 1, tiers));
}

std::optional<Models> loadModels(std::filesystem::path const& file) {
    std::ifstream in(file);
    const auto json = nlohmann::json::parse(in, nullptr, false);
    if (!json.is_object()) return std::nullopt;
    Models models;
    for (const auto& [name, corners] : json.items()) {
        auto& model = models[name];
        for (const auto& c : corners) {
            if (!c.is_array() || c.size() < 8) return std::nullopt;
            model.push_back({{c[0].get<float>(), c[1].get<float>(), c[2].get<float>()},
                             {c[3].get<float>(), c[4].get<float>()},
                             {c[5].get<float>(), c[6].get<float>(), c[7].get<float>()}});
        }
        if (model.size() % 3 != 0) return std::nullopt;
    }
    return models;
}

std::optional<Image> loadImage(std::filesystem::path const& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    int w = 0, h = 0, channels = 0;
    unsigned char* data = stbi_load_from_memory(bytes.data(), int(bytes.size()), &w, &h, &channels, 4);
    if (!data) return std::nullopt;
    Image image{w, h, std::vector<std::uint8_t>(data, data + std::size_t(w) * h * 4)};
    stbi_image_free(data);
    return image;
}

void buildMeteor(std::vector<Corner> const& model, Flight const& flight, glm::dvec3 eye, double seconds, Frame& out) {
    const glm::dvec3 origin = flight.position - eye;
    const glm::dvec3 direction = glm::length(flight.heading) > 0 ? glm::normalize(flight.heading) : glm::dvec3(0, -1, 0);
    const double heat = std::clamp(double(flight.heat), 0.0, 1.0);
    // MeteorRenderer: the rock at its spot, unturned, at full size; shock.fsh darkens it by half.
    const glm::vec4 shade(0.5f, 0.5f, 0.5f, 1.0f);
    for (const auto& c : model) out.rock.push_back(vertex(origin + glm::dvec3(c.position), c.uv, shade));
    if (heat <= 0) return;

    const double time = seconds * 0.5;
    const glm::vec2 blank(0.5f);
    for (std::size_t i = 0; i + 2 < model.size(); i += 3) {
        const glm::dvec3 a(model[i].position), b(model[i + 1].position), c(model[i + 2].position);
        const glm::dvec3 bary = (a + b + c) / 3.0;
        const glm::dvec3 normal = glm::normalize(glm::dvec3(model[i].normal));

        // shock.fsh: faces into the wind glow, through a flickering noise, hotter the lower it gets.
        const double facing = glm::dot(normal, direction);
        const double frame = std::floor(fract(seconds / 200) * 150);
        const double seed = hashPos(bary * 7.31);
        const double coarse = hash(seed * 97.1 + frame) * 2 - 1, fine = hash(seed * 53.7 + std::floor(fract(seconds * 1.3 / 200) * 150)) * 2 - 1;
        const auto glow = ramp((facing + (coarse + fine / 3) * 0.4) * heat * 4);
        if (glow.r + glow.g + glow.b > 0.01f) {
            const glm::dvec3 lift = normal * 0.01;
            for (int k = 0; k < 3; ++k)
                out.glow.push_back(vertex(origin + glm::dvec3(model[i + std::size_t(k)].position) + lift, blank, glm::vec4(glm::vec3(glow), 1)));
        }

        // flame.gsh: each face into the wind trails a three-layer flame that breathes.
        const glm::dvec3 face = glm::normalize(glm::cross(b - a, c - a));
        const double ahead = glm::dot(face, direction);
        if (ahead <= 0) continue;
        const double triSeed = hashPos(bary);
        const double slowSpeed = glm::mix(1.8, 4.2, triSeed), fastSpeed = glm::mix(7.0, 16.0, hash(triSeed + 0.1));
        const double flicker = glm::mix(0.15, 0.40, hash(triSeed + 0.5));
        const double throb = glm::mix(pulse(time * slowSpeed + triSeed), pulse(time * fastSpeed + hash(triSeed + 0.3)), flicker);
        const double length = glm::mix(18.0, 30.0, throb) * heat * 2;
        const glm::dvec3 tip = bary - direction * length * ahead;
        static const std::array<glm::vec4, 3> layers{glm::vec4(0.85f, 0.10f, 0.02f, 0.10f), glm::vec4(1.00f, 0.45f, 0.05f, 0.20f),
                                                      glm::vec4(1.00f, 0.95f, 0.55f, 0.60f)};
        for (int layer = 0; layer < 3; ++layer) {
            const double t = layer / 2.0;
            const double spread = glm::mix(1.0, 0.2, t), reach = glm::mix(1.0, 0.3, t) * glm::mix(0.85, 1.15, throb);
            glm::vec4 color = layers[std::size_t(layer)] * float(ahead * 2);
            color.a = layers[std::size_t(layer)].a * float(ahead);
            color = glm::min(color, glm::vec4(1));
            const glm::vec4 clear(glm::vec3(color), 0);
            const auto A = origin + glm::mix(bary, a, spread), B = origin + glm::mix(bary, b, spread), C = origin + glm::mix(bary, c, spread);
            const auto T = origin + glm::mix(bary, tip, reach);
            // The strip A B T C: triangles A B T and B T C... drawn as A B T and T B C.
            out.flame.push_back(vertex(A, blank, color)), out.flame.push_back(vertex(B, blank, color)), out.flame.push_back(vertex(T, blank, clear));
            out.flame.push_back(vertex(T, blank, clear)), out.flame.push_back(vertex(B, blank, color)), out.flame.push_back(vertex(C, blank, color));
        }
    }
}

void buildShard(glm::dvec3 position, double age, double spin, glm::dvec3 eye, std::vector<SceneVertex>& out) {
    constexpr double size = 0.4;
    // pose: up by half its size, turned about x then y (applied y first), centred.
    const double ax = glm::radians(age * 4.7 * spin), ay = glm::radians(age * 3.1 * spin);
    const auto turn = [&](glm::dvec3 p) {
        p = {p.x * std::cos(ay) + p.z * std::sin(ay), p.y, -p.x * std::sin(ay) + p.z * std::cos(ay)};
        return glm::dvec3(p.x, p.y * std::cos(ax) - p.z * std::sin(ax), p.y * std::sin(ax) + p.z * std::cos(ax));
    };
    const glm::dvec3 center = position - eye + glm::dvec3(0, size / 2, 0);
    static const std::array<std::array<glm::dvec3, 3>, 6> faces{{
        {glm::dvec3(1, 0, 0), glm::dvec3(0, 1, 0), glm::dvec3(0, 0, 1)},
        {glm::dvec3(-1, 0, 0), glm::dvec3(0, 1, 0), glm::dvec3(0, 0, -1)},
        {glm::dvec3(0, 1, 0), glm::dvec3(0, 0, 1), glm::dvec3(1, 0, 0)},
        {glm::dvec3(0, -1, 0), glm::dvec3(0, 0, -1), glm::dvec3(1, 0, 0)},
        {glm::dvec3(0, 0, 1), glm::dvec3(1, 0, 0), glm::dvec3(0, 1, 0)},
        {glm::dvec3(0, 0, -1), glm::dvec3(-1, 0, 0), glm::dvec3(0, 1, 0)},
    }};
    const glm::vec4 bright(1);
    for (const auto& [n, u, v] : faces) {
        std::array<SceneVertex, 4> q;
        const std::array<glm::vec2, 4> uv{glm::vec2(0, 1), glm::vec2(1, 1), glm::vec2(1, 0), glm::vec2(0, 0)};
        const std::array<glm::dvec2, 4> at{glm::dvec2(-1, -1), glm::dvec2(1, -1), glm::dvec2(1, 1), glm::dvec2(-1, 1)};
        for (int k = 0; k < 4; ++k)
            q[std::size_t(k)] = vertex(center + turn((n + u * at[std::size_t(k)].x + v * at[std::size_t(k)].y) * (size / 2)), uv[std::size_t(k)], bright);
        // Front toward the outside: n is u x v for every face above.
        for (int k : {0, 1, 2, 0, 2, 3}) out.push_back(q[std::size_t(k)]);
    }
}
}
