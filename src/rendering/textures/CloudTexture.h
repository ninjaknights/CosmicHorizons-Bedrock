#pragma once
#include "rendering/textures/CloudField.h"
#include "rendering/textures/ShaderTexture.h"

#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace cosmos::clouds {
// What shaders/clouds.hlsli reads to draw a planet's clouds: the field's three keyframes, baked at
// full size and again small for planets far away, and the cloud settings. Takes a while; run it off
// the render thread.
ShaderTexture bake(Lattice const& lattice, Clouds const& clouds);

// Texture coordinate on cube face `face` (cubeFaces order) at `local` (0..1): each face fills the
// middle half of its own cell, so the shader can always tell which face it is on.
glm::vec2 shaderUv(int face, glm::dvec2 local);

// Vertex colour: the light reaching the cloud (0.05 + 0.8 * wrapped light), and the drift and morph
// at `ticks`.
glm::vec4 shaderColor(Clouds const& clouds, double ticks, float shade);
}
