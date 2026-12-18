// Port of the Cosmic Horizons planet surface shader (CC BY-NC-SA 4.0, (c) GHO__ST):
// core/universe/planet/surface/surface.fsh, include/universe/planet/surface/flow.glsl and
// normal_map.glsl, include/lighting/wrap_diffuse.glsl, with SurfaceLayer.java's constants and the
// cube shard's sphere normals (shape/cube.shard, Normal(Position)).
#include "rendering/textures/SurfaceDetail.h"
#include "rendering/meshes/CubeFaces.h"
#include "rendering/textures/CubeNet.h"

#include <algorithm>
#include <cmath>
#include <execution>
#include <fstream>
#include <glm/geometric.hpp>
#include <glm/vec4.hpp>
#include <iterator>
#include <numeric>
#include <optional>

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

namespace cosmos::detail {
namespace {
constexpr double surfaceWrap = 0.1454823; // SURFACE_WRAP
constexpr double ambient = 0.04, specularStrength = 1.2, flowSpeed = 1.0, flowIntensity = 0.28;
constexpr int shininess = 128;
constexpr std::size_t texels = std::size_t(width) * height;

// A decoded PNG, RGBA8.
struct Image {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;

    glm::vec4 at(int x, int y) const {
        const auto* t = &rgba[(std::size_t(y) * width + std::size_t(x)) * 4];
        return {t[0], t[1], t[2], t[3]};
    }
    // Bilinear, texel coordinates with centers at +0.5, clamped to a rectangle.
    glm::vec4 clamped(double x, double y, int x0, int y0, int w, int h) const {
        x -= 0.5, y -= 0.5;
        const int i = int(std::floor(x)), j = int(std::floor(y));
        const float fx = float(x - i), fy = float(y - j);
        const auto c = [&](int a, int b) { return at(std::clamp(a, x0, x0 + w - 1), std::clamp(b, y0, y0 + h - 1)); };
        return glm::mix(glm::mix(c(i, j), c(i + 1, j), fx), glm::mix(c(i, j + 1), c(i + 1, j + 1), fx), fy);
    }
    // Bilinear at a texture coordinate, wrapping (a repeating sampler).
    glm::vec4 repeat(double u, double v) const {
        const double x = u * width - 0.5, y = v * height - 0.5;
        const int i = int(std::floor(x)), j = int(std::floor(y));
        const float fx = float(x - i), fy = float(y - j);
        const auto c = [&](int a, int b) { return at(((a % width) + width) % width, ((b % height) + height) % height); };
        return glm::mix(glm::mix(c(i, j), c(i + 1, j), fx), glm::mix(c(i, j + 1), c(i + 1, j + 1), fx), fy);
    }
};

std::optional<Image> loadImage(std::filesystem::path const& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    int w = 0, h = 0, channels = 0;
    unsigned char* data = stbi_load_from_memory(bytes.data(), int(bytes.size()), &w, &h, &channels, 4);
    if (!data) return std::nullopt;
    Image image{w, h, std::vector<std::uint8_t>(data, data + std::size_t(w) * h * 4)};
    stbi_image_free(data);
    if (w < 8 || h < 4) return std::nullopt;
    return image;
}

// Where a detail texel lies on the cube, and its net cell.
struct Texel {
    int face;
    glm::dvec3 point; // On the [-1, 1] cube.
};
Texel texelAt(std::size_t index) {
    const int x = int(index % width), y = int(index / width);
    const int face = y / faceSize * 3 + x / faceSize;
    const double u = double(x % faceSize) / (faceSize - 1), v = double(y % faceSize) / (faceSize - 1);
    return {face, cubePoint(cubeFaces[std::size_t(face)], u, v)};
}

// Texel coordinates in a net image for a cube point (texel centers edge to edge in each cell).
glm::dvec2 netTexel(Image const& image, NetPoint const& n) {
    const int w = image.width / 4, h = image.height / 2;
    return {n.column * w + 0.5 + n.s * (w - 1), n.row * h + 0.5 + n.t * (h - 1)};
}
glm::vec4 sampleNet(Image const& image, NetPoint const& n) {
    const int w = image.width / 4, h = image.height / 2;
    const auto at = netTexel(image, n);
    return image.clamped(at.x, at.y, n.column * w, n.row * h, w, h);
}
}

struct Maps {
    std::vector<std::uint8_t> albedo;   // RGBA8 per texel.
    std::vector<std::int16_t> normal;   // Perturbed normal in the planet frame, x 32767; empty without a normal map.
    std::vector<std::uint8_t> specular; // Specular weight; empty without a specular map.
    std::vector<std::uint8_t> night;    // RGBA8; empty without a night map.
    std::vector<std::uint8_t> emissive; // RGBA8; empty without an emissive map.
    // Gas bands: each texel's net coordinate and its flow offset (both in net UV), and the whole net.
    std::vector<glm::vec4> flow;
    Image net;
};

glm::vec2 uv(int face, glm::dvec2 local) {
    const glm::dvec2 pixel = glm::dvec2(face % 3, face / 3) * double(faceSize) + 0.5 + local * double(faceSize - 1);
    return glm::vec2(pixel / glm::dvec2(width, height));
}

bool flows(Maps const& maps) { return !maps.flow.empty(); }
bool glossy(Maps const& maps) { return !maps.specular.empty(); }

std::array<bool, 6> visibleFaces(glm::dvec3 camera) {
    std::array<bool, 6> result{};
    for (std::size_t f = 0; f < 6; ++f) result[f] = glm::dot(cubeFaces[f].normal, camera) > 1;
    return result;
}

std::shared_ptr<const Maps> load(Body const& body, std::filesystem::path const& textureRoot, std::vector<std::string>* missing) {
    if (body.albedo.empty() || textureRoot.empty()) return nullptr;
    const auto read = [&](std::string const& relative) -> std::optional<Image> {
        if (relative.empty()) return std::nullopt;
        auto image = loadImage(textureRoot / relative);
        if (!image && missing) missing->push_back(relative);
        return image;
    };
    auto albedo = read(body.albedo);
    if (!albedo) return nullptr;
    const auto normal = read(body.normal), specular = read(body.specular), night = read(body.night), emissive = read(body.emissive);
    // surface.fsh only flows a gas surface, and a normal map wins over a flow map (TextureChannel).
    const auto flowMap = normal ? std::nullopt : read(body.flow);

    auto maps = std::make_shared<Maps>();
    maps->albedo.resize(texels * 4);
    if (normal) maps->normal.resize(texels * 3);
    if (specular) maps->specular.resize(texels);
    if (night) maps->night.resize(texels * 4);
    if (emissive) maps->emissive.resize(texels * 4);
    if (flowMap) maps->flow.resize(texels);
    std::vector<int> rows(height);
    std::iota(rows.begin(), rows.end(), 0);
    std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int row) {
        for (std::size_t i = std::size_t(row) * width, end = i + width; i < end; ++i) {
            const auto texel = texelAt(i);
            const auto n = netPoint(texel.point);
            const auto put = [](std::vector<std::uint8_t>& out, std::size_t at, glm::vec4 c) {
                for (int k = 0; k < 4; ++k) out[at * 4 + std::size_t(k)] = std::uint8_t(std::clamp(c[k], 0.0f, 255.0f) + 0.5f);
            };
            put(maps->albedo, i, sampleNet(*albedo, n));
            if (night) put(maps->night, i, sampleNet(*night, n));
            if (emissive) put(maps->emissive, i, sampleNet(*emissive, n));
            if (specular) maps->specular[i] = std::uint8_t(std::clamp(sampleNet(*specular, n).r, 0.0f, 255.0f) + 0.5f);
            if (normal) {
                // perturbNormal: tangent-space sample onto (tangent, bitangent, sphere normal).
                const auto raw = glm::dvec3(sampleNet(*normal, n)) / 255.0 * 2.0 - 1.0;
                const auto perturbed = glm::normalize(n.tangent * raw.x + n.bitangent * raw.y + glm::normalize(texel.point) * raw.z);
                for (int k = 0; k < 3; ++k) maps->normal[i * 3 + std::size_t(k)] = std::int16_t(std::lround(perturbed[k] * 32767));
            }
            if (flowMap) {
                const auto at = netTexel(*flowMap, n);
                const auto f = glm::dvec2(flowMap->clamped(at.x, at.y, 0, 0, flowMap->width, flowMap->height)) / 255.0;
                glm::dvec2 direction = (f - 0.5) * 2.0;
                direction.x = -direction.x;
                const auto netAt = netTexel(*albedo, n) / glm::dvec2(albedo->width, albedo->height);
                // Too little flow keeps the static colour (flowedAlbedo's early out).
                const auto offset = glm::dot(direction, direction) < 0.0001 ? glm::dvec2(0) : direction * flowIntensity;
                maps->flow[i] = glm::vec4(float(netAt.x), float(netAt.y), float(offset.x), float(offset.y));
            }
        }
    });
    if (flowMap) maps->net = std::move(*albedo);
    return maps;
}

std::shared_ptr<const std::vector<std::uint8_t>> shade(Request const& request) {
    auto out = std::make_shared<std::vector<std::uint8_t>>();
    if (request.previous && request.previous->size() == byteCount) *out = *request.previous;
    else out->assign(byteCount, 0);
    if (!request.maps) return out;
    const auto& maps = *request.maps;
    const auto light = glm::normalize(request.light);
    // flow.glsl: two samples half a cycle apart, crossfaded so neither is seen jumping back.
    const double phaseA = request.ticks * 0.005 * flowSpeed - std::floor(request.ticks * 0.005 * flowSpeed);
    const double phaseB = phaseA + 0.5 >= 1 ? phaseA - 0.5 : phaseA + 0.5;
    const float phaseMix = float(std::abs(phaseA * 2 - 1));

    std::vector<int> rows;
    for (int y = 0; y < height; ++y)
        for (int column = 0; column < 3; ++column)
            if (request.faces[std::size_t(y / faceSize * 3 + column)]) rows.push_back(y * 3 + column);
    std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int job) {
        const int y = job / 3, column = job % 3;
        for (std::size_t i = std::size_t(y) * width + std::size_t(column) * faceSize, end = i + faceSize; i < end; ++i) {
            const auto texel = texelAt(i);
            glm::dvec3 base(maps.albedo[i * 4], maps.albedo[i * 4 + 1], maps.albedo[i * 4 + 2]);
            if (!maps.flow.empty()) {
                const auto& f = maps.flow[i];
                if (f.z != 0 || f.w != 0) {
                    const auto a = maps.net.repeat(f.x + f.z * phaseA, f.y + f.w * phaseA);
                    const auto b = maps.net.repeat(f.x + f.z * phaseB, f.y + f.w * phaseB);
                    const auto flowed = glm::mix(a, b, phaseMix);
                    if (flowed.a >= 0.99f * 255) base = glm::dvec3(flowed);
                }
            }
            base /= 255.0;
            const auto normal = maps.normal.empty()
                                    ? glm::normalize(texel.point)
                                    : glm::dvec3(maps.normal[i * 3], maps.normal[i * 3 + 1], maps.normal[i * 3 + 2]) / 32767.0;
            const double nDotL = glm::dot(normal, light);
            const double diffuse = std::max((nDotL + surfaceWrap) / (1 + surfaceWrap), 0.0);
            double specular = 0;
            if (!maps.specular.empty() && nDotL > 0) {
                const double weight = specularStrength * maps.specular[i] / 255.0;
                if (weight > 0.01) {
                    const auto view = glm::normalize(request.camera - texel.point);
                    const auto reflected = 2 * nDotL * normal - light; // reflect(-L, N)
                    double angle = std::max(glm::dot(reflected, view), 0.0);
                    for (int k = 1; k < shininess; k *= 2) angle *= angle; // angle^128
                    specular = angle * weight;
                }
            }
            auto color = (ambient + diffuse + specular) * base;
            if (!maps.night.empty() && nDotL < 0) {
                const glm::dvec4 night(maps.night[i * 4], maps.night[i * 4 + 1], maps.night[i * 4 + 2], maps.night[i * 4 + 3]);
                color = glm::mix(color, glm::dvec3(night) / 255.0, night.a / 255.0 * std::min(-nDotL, 1.0));
            }
            if (!maps.emissive.empty()) color += glm::dvec3(maps.emissive[i * 4], maps.emissive[i * 4 + 1], maps.emissive[i * 4 + 2]) / 255.0;
            auto* px = &(*out)[i * 4];
            for (int k = 0; k < 3; ++k) px[k] = std::uint8_t(std::clamp(color[k], 0.0, 1.0) * 255 + 0.5);
            px[3] = 255;
        }
    });
    return out;
}
}
