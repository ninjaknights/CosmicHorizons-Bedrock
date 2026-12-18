#pragma once
#include <cstdint>
#include <vector>

namespace cosmos {
// A texture our shaders (shaders/space.hlsl) recognise: pictures plus the numbers they need.
// Straight RGBA8. Alpha is nearly zero, so that if the game's own shader ever draws it nothing shows.
struct ShaderTexture {
    int width = 0, height = 0;
    std::vector<std::uint8_t> pixels;

    ShaderTexture(int width, int height);
    void put(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b);
    // Writes the six-letter marker and the numbers, starting three quarters along the middle row
    // (or `row` rows below it).
    void describe(char const (&marker)[7], std::vector<float> const& numbers, int row = 0);
};

// A vertex colour channel that reaches the shader as exactly this byte: a quarter step above it, so
// it survives both rounding and truncation.
inline float colorByte(int byte) { return float((byte + 0.25) / 255.0); }

// A scale sent in 13 bits, as octaves in 1/256 steps. -1 if it cannot be.
int scaleCode(double scale);
double decodeScale(int code);
}
