#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace cosmos::shaders {
// Our versions of some of the game's fragment shaders (assets/cosmos/shaders/space.bin, made
// by tools/build_shaders.py), keyed by the hash and size of the game shader each one stands in for.
struct Replacements {
    struct Key {
        std::uint64_t hash;
        std::uint32_t size;
        bool operator==(Key const&) const = default;
    };
    struct KeyHash {
        std::size_t operator()(Key const& key) const { return std::size_t(key.hash ^ key.size); }
    };
    std::unordered_map<Key, std::vector<std::uint8_t>, KeyHash> shaders;
};
// Empty when the data is damaged.
Replacements readReplacements(std::span<const std::uint8_t> data);

struct Patched {
    std::vector<std::uint8_t> material; // The whole material file.
    int replaced = 0;                   // How many shaders in it are now ours.
};
// Puts the replacements into a compiled RenderDragon material (.material.bin, version 26).
// Everything else is copied as it is, so a material with shaders we do not know stays unchanged.
Patched patchMaterial(std::span<const std::uint8_t> material, Replacements const& replacements);
}
