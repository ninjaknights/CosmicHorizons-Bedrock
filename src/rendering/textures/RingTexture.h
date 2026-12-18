#pragma once
#include "rendering/meshes/RingDust.h"
#include "rendering/textures/PlanetAtlas.h"
#include "rendering/textures/ShaderTexture.h"

#include <glm/mat3x3.hpp>
#include <glm/vec3.hpp>
#include <vector>

namespace cosmos::rings {
// What shaders/rings.hlsli reads to draw a ring's sheet. The numbers change as the planet orbits
// its star; the texture is small enough to upload again whenever they do.
std::vector<float> shaderNumbers(Ring const& ring, atlas::RingProfile const& profile, glm::dmat3 const& frame, glm::dvec3 light, double planetHalf);
ShaderTexture shaderTexture(atlas::RingProfile const& profile, std::vector<float> const& numbers);

// Texture coordinate at a point of the sheet, in blocks in the ring's own frame.
glm::vec2 shaderUv(Ring const& ring, glm::dvec3 point);
// Vertex colour: sunlight that gets past other bodies, and the scene's scale (ShaderTexture.h).
glm::vec4 shaderColor(float lit, int scaleCode);
}
