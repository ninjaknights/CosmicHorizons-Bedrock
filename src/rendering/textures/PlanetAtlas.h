#pragma once
#include "rendering/lighting/Temperature.h"
#include "rendering/textures/CloudField.h"
#include "universe/Universe.h"

#include <cstdint>
#include <filesystem>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <string>
#include <vector>

namespace cosmos::atlas {
// One texture per star system: 256-texel cells, eight per row.
inline constexpr int cell = 256;
inline constexpr int columns = 8;
inline constexpr int width = cell * columns;
inline constexpr int maxRows = 64; // 16,384 texels high.
inline constexpr int skyFace = 2 * cell;
inline constexpr int skyRows = 4; // Six 512-texel faces, four side by side per band.

struct Cell {
    int column = -1, row = -1;
    bool valid() const { return row >= 0; }
};

// Where each part of a system lives. Body rows hold six cube faces in cubeFaces order.
struct Layout {
    int rows = 0;
    std::vector<int> surface; // Per body: surface row, or -1 (black holes).
    std::vector<int> night;   // Per body: city lights row, or -1.
    std::vector<int> clouds;  // Per body: cloud cover row (white, alpha = cover), or -1.
    std::vector<std::vector<Cell>> rings; // Per body, per ring: the ring strip stretched over a cell.
    std::vector<Cell> particles; // Per body: the faces of its ring dust (see particleUv), or invalid.
    std::vector<Cell> disc;   // Per body: accretion disc seen from above, or invalid.
    Cell white, ghost, core;  // Plain white; the two lens flare ghost sprites.
    int skyRow = 0;
    int height() const { return rows * cell; }
};
Layout layout(StarSystem const& system);

// UV inside a cell. Samples texel centers so point filtering never reads a neighbor cell.
glm::vec2 uv(Layout const& layout, Cell cell, glm::dvec2 local);
inline glm::vec2 uv(Layout const& layout, int column, int row, glm::dvec2 local) { return uv(layout, Cell{column, row}, local); }
// UV on one of a ring particle's six faces, at full size (coarse = 0) or a quarter of it (1).
glm::vec2 particleUv(Layout const& layout, Cell cell, int face, glm::dvec2 local, int coarse);
// UV on a skybox face; local (0,0)..(1,1) maps to the face's texel centers edge to edge.
glm::vec2 skyUv(Layout const& layout, int face, glm::dvec2 local);
inline constexpr int skyFaceX(int face) { return face % 4 * skyFace; }
inline int skyFaceY(Layout const& layout, int face) { return layout.skyRow * cell + face / 4 * skyFace; }

// A ring strip, inner edge first, straight RGBA in 0..1.
struct RingProfile {
    std::vector<glm::vec4> texels; // Smoothed, for shadows.
    std::vector<glm::vec4> strip;  // As drawn, up to 4096 texels.
    float meanAlpha = 0;
    glm::vec4 at(double fraction) const;    // From `texels`.
    glm::vec4 sharp(double fraction) const; // From `strip`.
};

struct GeneratedAtlas {
    std::string system;
    Layout layout;
    std::vector<std::uint8_t> pixels;  // Straight RGBA8, row-major, top row first.
    std::vector<std::string> missing;  // Texture files that could not be loaded.
    std::vector<std::vector<RingProfile>> rings; // Per body, per ring (for shadows and particles).
    std::vector<StarColors> stars;     // Per body (meaningful for stars).
    std::vector<DiscColors> discs;     // Per body (meaningful for black holes).
    std::vector<glm::dvec3> particles; // Per body: the average colour of its ring dust's faces.
    clouds::Lattice lattice;           // The noise clouds are baked from (empty without clouds).
};

// Builds a system's atlas. Surfaces come from 4x2 cube-net PNGs under `textureRoot` (the folder
// holding universe/system/...); a missing file falls back to a procedural surface. Clouds,
// accretion discs and the skybox are baked from the Cosmic Horizons shaders. Deterministic for a
// given build and texture set.
GeneratedAtlas generate(StarSystem const& system, std::filesystem::path const& textureRoot = {});
}
