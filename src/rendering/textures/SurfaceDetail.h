#pragma once
#include "universe/Universe.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <memory>
#include <string>
#include <vector>

namespace cosmos::detail {
// Close-up planet surfaces at the Cosmic Horizons textures' own resolution (512 texels per cube
// face), lit per texel on the CPU after the Cosmic Horizons surface shader (surface.fsh): sphere
// normals, normal maps, specular maps, flowing gas bands, night maps and emissive maps.
// One texture per planet: the six faces in cubeFaces order, three across and two down.
inline constexpr int faceSize = 512, width = 3 * faceSize, height = 2 * faceSize;
inline constexpr std::size_t byteCount = std::size_t(width) * height * 4;

// Texture coordinates of a point on cube face `face` at local (0..1, 0..1), on texel centers.
glm::vec2 uv(int face, glm::dvec2 local);

// A planet's source maps, resampled onto the six faces. Loading takes a few hundred milliseconds.
struct Maps;
// Null when the planet has no albedo texture on disk. Missing optional maps are skipped and
// listed in `missing` (relative paths).
std::shared_ptr<const Maps> load(Body const& body, std::filesystem::path const& textureRoot, std::vector<std::string>* missing = nullptr);
bool flows(Maps const& maps);  // Gas bands move with time.
bool glossy(Maps const& maps); // Specular highlights move with the camera.

struct Request {
    std::shared_ptr<const Maps> maps;
    glm::dvec3 light{0, 1, 0};  // Unit direction toward the light, in the planet's frame.
    glm::dvec3 camera{0, 0, 4}; // Camera position in the planet's frame, in half-edges.
    double ticks = 0;
    std::array<bool, 6> faces{true, true, true, true, true, true};
    // Faces left out keep these pixels (byteCount bytes); without them they start black.
    std::shared_ptr<const std::vector<std::uint8_t>> previous;
};

// RGBA8, width x height, top row first: albedo x (ambient + wrapped diffuse + specular), night
// map blended in on the dark side, emissive added.
std::shared_ptr<const std::vector<std::uint8_t>> shade(Request const& request);

// Faces the camera can see (it is outside the face's plane).
std::array<bool, 6> visibleFaces(glm::dvec3 camera);
}
