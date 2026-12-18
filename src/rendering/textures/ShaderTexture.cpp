#include "rendering/textures/ShaderTexture.h"

#include <bit>
#include <cmath>

namespace cosmos {
ShaderTexture::ShaderTexture(int w, int h) : width(w), height(h), pixels(std::size_t(w) * std::size_t(h) * 4, 0) {
    for (std::size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 1;
}

void ShaderTexture::put(int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    auto* texel = &pixels[(std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4];
    texel[0] = r, texel[1] = g, texel[2] = b;
}

void ShaderTexture::describe(char const (&marker)[7], std::vector<float> const& numbers, int row) {
    // Keep in step with the start of shaders/space.hlsl.
    int x = width * 3 / 4;
    const int y = height / 2 + row;
    for (int i = 0; i < 6; i += 3) put(x++, y, std::uint8_t(marker[i]), std::uint8_t(marker[i + 1]), std::uint8_t(marker[i + 2]));
    for (const float value : numbers) {
        const auto bits = std::bit_cast<std::uint32_t>(value);
        put(x++, y, std::uint8_t(bits >> 24), std::uint8_t(bits >> 16), std::uint8_t(bits >> 8));
        put(x++, y, std::uint8_t(bits), 0, 0);
    }
}

int scaleCode(double scale) {
    const double step = (std::log2(scale) + 24) * 256;
    return step > -0.5 && step < 8191.5 ? int(std::lround(step)) : -1;
}
double decodeScale(int code) { return std::exp2(code / 256.0 - 24); }
}
