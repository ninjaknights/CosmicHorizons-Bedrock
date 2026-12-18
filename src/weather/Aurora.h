#pragma once
#include "rendering/meshes/SpaceMeshes.h"
#include "rendering/textures/ShaderTexture.h"
#include "universe/Universe.h"

#include <cstdint>
#include <string>
#include <vector>

// Cosmic Horizons auroras (AuroraBlend, AuroraRenderer and its aurora shaders): eight curtains of
// light hung around the viewer every third night, each a row of thin glowing boxes ("pillars") the
// shader looks through. Our port of that shader is shaders/aurora.hlsli; without shaders each
// curtain is one ribbon whose vertex colours carry what would show. No game types here.
namespace cosmos::aurora {
// Size of the sky the curtains fill: AuroraRenderer fits them to the view distance; this is a
// far plane of about 2100 blocks.
inline constexpr double fadeEnd = 2000;
inline constexpr int curtainCount = 8;

// AuroraBlend.auroraDay: aurora nights come every third day.
bool auroraDay(std::int64_t dayTime);
// How dark the sky is for it (the star brightness, doubled), from the time of day where 0 is noon.
double visibility(double timeOfDay);
// AuroraBlend.update: eases towards the target over FADE_SECONDS, then smoothsteps.
struct Fade {
    double blend = 0;
    double step(double target, double seconds); // Returns the smoothed blend.
};

// aurora.fsh streakWave as a tiling texture of vertical rays, `rayPeriod` blocks a tile, two tiles
// wide (so each quad's coordinates stay inside it): what the ribbon is too coarse to carry.
inline constexpr int textureWidth = 256, textureHeight = 4;
inline constexpr double rayPeriod = 240;
std::vector<std::uint8_t> rayTexture(); // RGBA.

// Whether a biome is listed ("#tag" entries match by the tags given).
bool inBiomes(std::vector<std::string> const& biomes, std::string const& biome, std::vector<std::string> const& tags);

// ---- With the shader ----
struct Pillar {
    glm::dvec3 middle; // From the eye.
    glm::dvec2 along;  // The curtain's direction, level.
    double tip, brightness, halfLength, tall, extra, start, slope;
};
struct Field {
    std::vector<Pillar> pillars;
    glm::dvec2 phase;
    double sizeX, thickness;
};
Field field(double seconds);
// The far sides of the pillars' boxes around the eye, scaled; numbered for the shader's texture.
void buildPillars(Field const& field, double scale, std::vector<SceneVertex>& out);
// `camera` is where the eye is in the space the boxes are drawn in.
ShaderTexture shaderTexture(AuroraWeather const& colors, Field const& field, double blend, glm::dvec3 camera);

// ---- Without it ----
// The curtains at a time (in seconds of game time), camera-centred and scaled by `scale`, as
// additive vertices. `blend` scales their light.
void build(AuroraWeather const& colors, double seconds, double blend, double scale, std::vector<SceneVertex>& out);
}
