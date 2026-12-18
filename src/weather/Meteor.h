#pragma once
#include "rendering/meshes/SpaceMeshes.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

// Cosmic Horizons' falling meteors as drawn (MeteorRenderer with its reentry shock and flame
// shaders) and their shards (MeteorShardRenderer). No game types here.
namespace cosmos::meteor {
constexpr int materials = 3, tiers = 3;
// MeteorType names: carbon, iron and stone, three sizes each ("iron_meteor_2").
std::string typeName(int material, int tier);

struct Corner {
    glm::vec3 position;
    glm::vec2 uv; // In meteor_atlas.png, image rows down.
    glm::vec3 normal;
};
// The nine rock models (meteors.json, from Cosmic Horizons' models/universe/*_meteor_*.obj), three
// corners a triangle, by type name.
using Models = std::map<std::string, std::vector<Corner>>;
std::optional<Models> loadModels(std::filesystem::path const& file);

struct Image {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
};
std::optional<Image> loadImage(std::filesystem::path const& file);

// A meteor in flight: where, which way, and how hot (MeteorRenderData: how far it has come down
// through air, 0 to 1; 0 where there is none).
struct Flight {
    glm::dvec3 position, heading;
    int material = 0, tier = 1;
    float heat = 0;
};
struct Frame {
    std::vector<SceneVertex> rock;  // Opaque, textured with the atlas.
    std::vector<SceneVertex> glow;  // Additive, untextured: the heated front (shock.fsh).
    std::vector<SceneVertex> flame; // Blended, untextured: the trail (flame.gsh).
};
// Camera-relative meshes of one meteor. `seconds` drives the flicker.
void buildMeteor(std::vector<Corner> const& model, Flight const& flight, glm::dvec3 eye, double seconds, Frame& out);

// MeteorShardRenderer: a small spinning cube (a magma block, 0.4 wide) at `position`, `age` ticks
// old; `spin` varies per shard. Uvs cover the whole texture on each face.
void buildShard(glm::dvec3 position, double age, double spin, glm::dvec3 eye, std::vector<SceneVertex>& out);
}
