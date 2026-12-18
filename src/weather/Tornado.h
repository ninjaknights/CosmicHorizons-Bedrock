#pragma once
#include "rendering/meshes/SpaceMeshes.h"
#include "rendering/textures/ShaderTexture.h"
#include "weather/Storm.h"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <array>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

// How Cosmic Horizons draws its storms (TornadoRenderer with storm.vsh and storm.fsh, StormVisual,
// StormDebris and StormSky): the funnel models twisted by scrolling noise, the blocks flying around
// them and the darkened sky. No game types here.
namespace cosmos::storm {
// tornado.obj and twister.obj, and noise.png as a smaller tiling picture.
struct Model {
    struct Corner {
        glm::dvec3 position;
        glm::dvec2 uv;
        glm::dvec3 normal; // Smooth.
    };
    std::vector<Corner> corners;
    std::vector<std::array<int, 4>> quads;
    double top = 1;
};
inline constexpr int noiseSize = 256;
struct Art {
    Model twister, tornado;
    std::vector<std::uint8_t> noise; // noiseSize x noiseSize.
    Model const& of(Kind kind) const { return kind == Kind::Twister ? twister : tornado; }
};
std::optional<Art> loadArt(std::filesystem::path const& models, std::filesystem::path const& noise);

// What lights the funnels: the direction to the sun, the sky's colour and how bright its stars are.
struct Daylight {
    glm::dvec3 toSun{0, 1, 0};
    glm::vec3 sky{0.5f, 0.6f, 0.8f};
    double stars = 0;
};

// The same colour shaders/storm.hlsli gives a pixel of the funnel, alpha included. `light` is the
// sun on the surface (0 to 1), `facing` how squarely it faces the viewer.
glm::dvec4 shade(FunnelDraw const& funnel, Art const& art, Daylight const& sun, glm::dvec2 uv, double height, double light, double facing,
                 double seconds, bool shell);

// A funnel as triangles relative to the eye. `solid` is its body, shaded per corner and drawn with
// depth; `core` and `shell` are drawn over it by the shader, farthest triangles first, with the
// numbers of row `slot` in the texture below. Without the shader pass slot -1: then the body is
// split finer, the faded ends go to `core`, and both carry plain colours.
struct FunnelMesh {
    std::vector<SceneVertex> solid, core, shell;
};
inline constexpr int maxSlots = 16;
void buildFunnel(FunnelDraw const& funnel, Art const& art, Daylight const& sun, glm::dvec3 eye, double ticks, int slot, FunnelMesh& out);

// The numbers the shader needs for one funnel, rounded so that they only change when it shows.
std::vector<float> shaderNumbers(FunnelDraw const& funnel, Daylight const& sun);
ShaderTexture shaderTexture(Art const& art, std::vector<std::vector<float>> const& funnels);

// StormDebris: the blocks flying around a funnel, by texture name.
void buildDebris(FunnelDraw const& funnel, glm::dvec3 eye, double ticks, double brightness,
                 std::map<std::string, std::vector<SceneVertex>>& out);

// StormSky: how much the sky takes the storm's colour, eased over time.
struct SkyMood {
    double blend = 0;
    glm::dvec3 color{0}, display{0};
    void step(std::vector<FunnelDraw> const& funnels, glm::dvec3 eye, double sunHeight, double elapsedTicks);
    glm::dvec3 tint(glm::dvec3 sky) const;
};
}
