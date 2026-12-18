#pragma once
#include "rendering/lighting/Temperature.h"
#include "rendering/textures/PlanetAtlas.h"
#include "universe/Universe.h"

#include <array>
#include <cstdint>
#include <glm/mat3x3.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <vector>

namespace cosmos::hole {
// The black hole is ray traced per texel on the CPU, after view_disc.glsl, into a texture laid
// over the part of the screen its model cube covers.
inline constexpr int imageWidth = 640, imageHeight = 448;
// The traced rectangle reaches this far past the screen edges (in NDC), so an image drawn a frame
// late still covers the screen while the camera turns.
inline constexpr double screenMargin = 0.15;

// What lensed rays see behind the hole: the system's baked sky and its stars.
struct Backdrop {
    atlas::GeneratedAtlas const* art = nullptr;
    struct Star {
        glm::dvec3 center;
        double radius;
        glm::dvec3 color;
    };
    std::vector<Star> stars;
};

// Everything one trace needs. Pointers must outlive the trace.
struct Request {
    Body const* body = nullptr;
    DiscColors colors;
    glm::dvec3 center{}, camera{};
    glm::dmat3 rotation{1};
    glm::dmat4 viewProjection{1}; // Camera-relative.
    double ticks = 0;
    Backdrop backdrop;
};

struct Image {
    bool visible = false;
    // Camera-relative unit directions through the image's corners: top left, top right, bottom
    // right, bottom left, and the direction its plane faces. The image stays fixed to these
    // directions, so it can be drawn after the camera has turned.
    std::array<glm::dvec3, 4> corners{};
    glm::dvec3 forward{0, 0, 1};
    // Straight RGBA8, imageWidth x imageHeight, top row first.
    std::vector<std::uint8_t> pixels;
};

Image trace(Request const& request);

// Corners of the quad that shows `image`, `depth` blocks in front of the camera along its
// forward direction (camera-relative), in the image's corner order.
std::array<glm::dvec3, 4> quad(Image const& image, double depth);

// One ray, for tests: the colour (rgb) and coverage (a) the shader gives a world direction.
glm::dvec4 shade(Request const& request, glm::dvec3 direction);

// The baked sky's colour in a world direction (0..1).
glm::dvec3 skyColor(atlas::GeneratedAtlas const& art, glm::dvec3 direction);
}
