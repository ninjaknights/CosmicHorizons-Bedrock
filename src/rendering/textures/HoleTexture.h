#pragma once
#include "rendering/meshes/SpaceMeshes.h"
#include "rendering/textures/BlackHoleView.h"

#include <cstdint>
#include <vector>

namespace cosmos::hole {
// What the graphics card needs to ray trace a black hole itself, every pixel of every frame, as
// Cosmic Horizons does (shaders/black_hole.hlsli). Numbers that stay the same go into a texture
// with the sky; the camera and the disc's turn travel in the mesh.
inline constexpr int shaderTextureWidth = 2048, shaderTextureHeight = 1024;

// The numbers for one black hole: rotation, shape, colours and the stars its light bends around.
std::vector<float> shaderConstants(Request const& request);
// See ShaderTexture.h.
std::vector<std::uint8_t> shaderTexture(atlas::GeneratedAtlas const& art, std::vector<float> const& constants);

// The model cube's sides that face away from the camera, relative to it and scaled by `scale`
// (render blocks per block). Each pixel of the cube's outline is covered exactly once.
std::vector<SceneVertex> shaderCube(Request const& request, double scale);
}
