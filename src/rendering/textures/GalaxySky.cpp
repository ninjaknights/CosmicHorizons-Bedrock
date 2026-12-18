// Port of the Cosmic Horizons skybox bake (CC BY-NC-SA 4.0, (c) GHO__ST):
// soul/shaders/program/sky/skybox/galaxy.fsh and include/sky/skybox/{noise,palette,field,stars,
// params,march_config}.glsl, plus SkyboxOrientation.
#include "rendering/textures/GalaxySky.h"

#include <algorithm>
#include <cmath>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/mat3x3.hpp>
#include <glm/vec2.hpp>

namespace cosmos::sky {
namespace {
using glm::vec2;
using glm::vec3;

float fract(float x) { return x - std::floor(x); }

float pseudoRandom(float value) { return fract(value * 0.371f * fract(value * 0.618f + 0.857f) + 0.431f); }

vec3 gradient(float hash, float seedOffset) {
    vec3 g(pseudoRandom(hash), 0, 0);
    g.y = fract(g.x * (seedOffset + 3.f));
    g.z = fract(g.y * (seedOffset + 3.f));
    return g;
}

float mix(float a, float b, float t) { return a + (b - a) * t; }

// Gradient noise over 8 corners; the cell index is dotted with a stride to form the hash.
float sampleNoise(vec3 p, float seedOffset) {
    const vec3 cellPos = glm::floor(p);
    const vec3 f = p - cellPos;
    const float hash = glm::dot(cellPos, vec3(1, 37, 129));
    float corner[8];
    for (int i = 0; i < 8; ++i) {
        const vec3 offset(float(i >> 2 & 1), float(i >> 1 & 1), float(i & 1)); // x, y, z bits
        const float h = hash + offset.x * 1 + offset.y * 37 + offset.z * 129;
        corner[i] = glm::dot(f - offset, gradient(h, seedOffset) * 2.f - 1.f);
    }
    const vec3 b = f * f * (3.f - f - f);
    return mix(mix(mix(corner[0], corner[1], b.z), mix(corner[2], corner[3], b.z), b.y),
               mix(mix(corner[4], corner[5], b.z), mix(corner[6], corner[7], b.z), b.y), b.x) * 0.6f + 0.6f;
}

// Five octaves, each 2.2x finer and weighted down by its scale.
float layered(vec3 p, float seedOffset) {
    float scale = 1, sum = 0;
    for (float octave = 0; octave < 5; ++octave) {
        scale += scale * 1.2f;
        sum += sampleNoise(p * scale, seedOffset + octave + 4.f) / scale;
    }
    return sum;
}

// Two fields sharing one hash per corner; the second flips the seed.
vec2 layered2(vec3 p, float seedOffset) {
    float scale = 1;
    vec2 sum(0);
    for (float octave = 0; octave < 5; ++octave) {
        scale += scale * 1.2f;
        sum += vec2(sampleNoise(p * scale, seedOffset + octave + 4.f), sampleNoise(p * scale, -seedOffset + octave + 4.f)) / scale;
    }
    return sum;
}

float density(vec3 p, float seed) {
    // y is squashed 10x, so this is a flat disc.
    const float falloffBase = std::max(1.f - glm::length(p * vec3(1, 10, 1)), 0.f);
    if (falloffBase == 0) return 0;
    const float falloff = falloffBase * falloffBase;
    const float voidBase = std::max(1.f - glm::length(p * vec3(1.3f, 17, 1.3f)), 0.f);
    if (voidBase == 0) return 2.7f * (layered(p * 7.f, seed) * 95.f - 34.f) * falloff;
    const vec2 pair = layered2(p * 7.f, seed);
    const float primary = pair.x * 95.f - 34.f;
    const float secondary = pair.y * 96.f - 47.f;
    const float blend = std::clamp(secondary * voidBase * voidBase * voidBase, 0.f, 1.f);
    return mix(2.7f * primary * falloff, -2.7f, blend);
}

vec3 colorGradient(vec3 p, Galaxy const& galaxy) {
    const vec3 core = galaxy.core, middle = galaxy.middle, edge = galaxy.edge;
    const float distance = glm::length(p);
    const float inner = std::clamp(distance * 3.f - 0.3f, 0.f, 1.f);
    const float outer = std::clamp(distance * 3.f - 0.75f, 0.f, 1.f);
    return glm::mix(core, glm::mix(middle, edge, outer), inner);
}

// Thresholded noise: only the highest peaks survive as stars.
float stars(vec3 direction, float scale, float seed, float seedShift, float power) {
    const float value = sampleNoise(direction * scale, seed + seedShift);
    return std::clamp(std::pow(value, power) * 4.f - 2.f, 0.f, 1.f) * 0.5f;
}

}

Galaxy prepare(Skybox const& sky) {
    Galaxy galaxy{sky.seed, sky.core, sky.middle, sky.edge, vec3(sky.distance, 0, 0.2f), {}};
    // The model matrix turns the galaxy into the world: Ry(y) Rx(x) Rz(z); its inverse takes view rays back.
    auto m = glm::rotate(glm::dmat4(1), glm::radians(sky.orientation.y), glm::dvec3(0, 1, 0));
    m = glm::rotate(m, glm::radians(sky.orientation.x), glm::dvec3(1, 0, 0));
    m = glm::rotate(m, glm::radians(sky.orientation.z), glm::dvec3(0, 0, 1));
    galaxy.skyToModel = glm::transpose(glm::dmat3(m));
    return galaxy;
}

glm::vec3 color(glm::dvec3 direction, Galaxy const& galaxy) {
    const vec3 ray = vec3(glm::normalize(galaxy.skyToModel * direction));
    constexpr int steps = 10;
    constexpr float stepSize = 0.1f, contribution = 0.008f;
    vec3 position = galaxy.start;
    vec3 light(0);
    for (int i = 0; i < steps; ++i) {
        position += ray * stepSize;
        light += density(position, galaxy.seed) * colorGradient(position, galaxy) * contribution;
    }
    light += stars(ray, 200, galaxy.seed, 7100, 7) + stars(ray, 300, galaxy.seed, 7200, 6);
    return glm::clamp(light * 0.7f, 0.f, 1.f);
}
}
