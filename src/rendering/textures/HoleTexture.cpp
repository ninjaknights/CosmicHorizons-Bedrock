#include "rendering/textures/HoleTexture.h"
#include "rendering/meshes/CubeFaces.h"
#include "rendering/textures/AccretionDisc.h"
#include "rendering/textures/ShaderTexture.h"

#include <algorithm>
#include <cmath>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/matrix.hpp>

namespace cosmos::hole {
namespace {
constexpr std::size_t maxStars = 4;
}

std::vector<float> shaderConstants(Request const& request) {
    const auto& accretion = *request.body->accretion;
    const double unit = disc::unit(accretion, request.body->edge);
    const auto toLocal = glm::transpose(request.rotation);
    std::vector<float> out;
    const auto add = [&](glm::dvec3 v) {
        for (int i = 0; i < 3; ++i) out.push_back(float(v[i]));
    };
    for (int row = 0; row < 3; ++row) add({toLocal[0][row], toLocal[1][row], toLocal[2][row]});
    out.push_back(float(disc::volume(accretion)));
    out.push_back(float(accretion.scale));
    out.push_back(float(accretion.twist));
    add(request.colors.inner), add(request.colors.middle), add(request.colors.outer), add(request.colors.bloom);
    const auto count = std::min(request.backdrop.stars.size(), maxStars);
    out.push_back(float(count));
    for (std::size_t s = 0; s < count; ++s) {
        const auto& star = request.backdrop.stars[s];
        add(toLocal * (star.center - request.center) / unit);
        out.push_back(float(star.radius / unit));
        add(star.color);
    }
    return out;
}

std::vector<std::uint8_t> shaderTexture(atlas::GeneratedAtlas const& art, std::vector<float> const& constants) {
    ShaderTexture out(shaderTextureWidth, shaderTextureHeight);
    if (!art.pixels.empty())
        for (int face = 0; face < 6; ++face)
            for (int y = 0; y < atlas::skyFace; ++y)
                for (int x = 0; x < atlas::skyFace; ++x) {
                    const auto* from = &art.pixels[(std::size_t(atlas::skyFaceY(art.layout, face) + y) * atlas::width + std::size_t(atlas::skyFaceX(face) + x)) * 4];
                    out.put(face % 4 * atlas::skyFace + x, face / 4 * atlas::skyFace + y, from[0], from[1], from[2]);
                }
    out.describe("CHBHOL", constants);
    return std::move(out.pixels);
}

std::vector<SceneVertex> shaderCube(Request const& request, double scale) {
    std::vector<SceneVertex> out;
    if (!request.body || !request.body->accretion) return out;
    const auto& accretion = *request.body->accretion;
    const double volume = disc::volume(accretion), unit = disc::unit(accretion, request.body->edge);
    const auto camera = glm::transpose(request.rotation) * (request.camera - request.center) / unit;
    // The shader recovers the camera from where the cube's corners end up, so it must know their
    // scale exactly: it is rounded to 1/256 of an octave and sent along.
    const int step = scaleCode(scale * unit);
    if (step < 0) return out;
    const double rounded = decodeScale(step);
    const double turn = disc::turned(accretion, request.ticks) / glm::two_pi<double>();
    const int phase = int((turn - std::floor(turn)) * 65536) & 65535;
    for (int f = 0; f < 6; ++f) {
        const auto& face = cubeFaces[std::size_t(f)];
        if (glm::dot(camera, face.normal) >= volume) continue; // Seen from outside: a near side.
        const glm::vec4 color(colorByte(f << 5 | step >> 8), colorByte(step & 255), colorByte(phase >> 8), colorByte(phase & 255));
        const auto corner = [&](double u, double v) {
            const auto p = request.rotation * ((cubePoint(face, u, v) * volume - camera) * rounded);
            return SceneVertex{glm::vec3(p), glm::vec2(u, v), color};
        };
        for (const auto& [u, v] : {std::pair{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}}) out.push_back(corner(u, v));
    }
    return out;
}
}
