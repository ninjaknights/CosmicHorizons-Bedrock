#include "worldgen/Noise.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <string>

namespace cosmos::worldgen {
namespace {
constexpr std::uint64_t golden = 0x9E3779B97F4A7C15u, silver = 0x6A09E667F3BCC909u;

std::uint64_t stafford13(std::uint64_t z) {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9u;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBu;
    return z ^ (z >> 31);
}

std::array<std::uint8_t, 16> md5(std::string_view text) {
    static constexpr int shifts[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    std::array<std::uint32_t, 4> state{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476};
    std::string data(text);
    data += char(0x80);
    while (data.size() % 64 != 56) data += char(0);
    const std::uint64_t length = text.size() * 8;
    for (int i = 0; i < 8; ++i) data += char(length >> (8 * i));
    for (std::size_t block = 0; block < data.size(); block += 64) {
        std::uint32_t words[16];
        for (int i = 0; i < 16; ++i) {
            words[i] = 0;
            for (int k = 0; k < 4; ++k) words[i] |= std::uint32_t(std::uint8_t(data[block + std::size_t(i * 4 + k)])) << (8 * k);
        }
        auto [a, b, c, d] = state;
        for (int i = 0; i < 64; ++i) {
            std::uint32_t mix;
            int word;
            if (i < 16) mix = (b & c) | (~b & d), word = i;
            else if (i < 32) mix = (d & b) | (~d & c), word = (5 * i + 1) % 16;
            else if (i < 48) mix = b ^ c ^ d, word = (3 * i + 5) % 16;
            else mix = c ^ (b | ~d), word = (7 * i) % 16;
            const auto constant = std::uint32_t(std::int64_t(std::floor(std::abs(std::sin(double(i + 1))) * 4294967296.0)));
            const auto sum = a + mix + constant + words[word];
            a = d, d = c, c = b;
            b += std::rotl(sum, shifts[i / 16][i % 4]);
        }
        state[0] += a, state[1] += b, state[2] += c, state[3] += d;
    }
    std::array<std::uint8_t, 16> digest;
    for (int i = 0; i < 16; ++i) digest[std::size_t(i)] = std::uint8_t(state[std::size_t(i / 4)] >> (8 * (i % 4)));
    return digest;
}

double smooth(double t) { return t * t * t * (t * (t * 6 - 15) + 10); }
double mix(double t, double a, double b) { return a + t * (b - a); }
double wrap(double value) { return value - std::floor(value / 33554432.0 + 0.5) * 33554432.0; }
}

Seed128 hashName(std::string_view name) {
    const auto digest = md5(name);
    Seed128 seed{};
    for (std::size_t i = 0; i < 8; ++i) seed.low = seed.low << 8 | digest[i], seed.high = seed.high << 8 | digest[i + 8];
    return seed;
}

std::uint64_t positionSeed(int x, int y, int z) {
    auto seed = std::uint64_t(std::int64_t(std::int32_t(std::uint32_t(x) * 3129871u))) ^ (std::uint64_t(std::int64_t(z)) * 116129781u) ^ std::uint64_t(std::int64_t(y));
    seed = seed * seed * 42317861u + seed * 11u;
    return std::uint64_t(std::int64_t(seed) >> 16);
}

Random::Random(std::uint64_t low, std::uint64_t high) : low(low), high(high) {
    if ((low | high) == 0) this->low = golden, this->high = silver;
}
Random::Random(std::int64_t seed) : Random(stafford13(std::uint64_t(seed) ^ silver), stafford13((std::uint64_t(seed) ^ silver) + golden)) {}

std::uint64_t Random::next() {
    const auto a = low;
    auto b = high;
    const auto result = std::rotl(a + b, 17) + a;
    b ^= a;
    low = std::rotl(a, 49) ^ b ^ (b << 21);
    high = std::rotl(b, 28);
    return result;
}

int Random::below(int bound) {
    const auto limit = std::uint32_t(bound);
    auto product = std::uint64_t(std::uint32_t(next())) * limit;
    if (std::uint32_t(product) < limit) {
        const auto least = (0u - limit) % limit;
        while (std::uint32_t(product) < least) product = std::uint64_t(std::uint32_t(next())) * limit;
    }
    return int(product >> 32);
}

Random RandomFactory::named(std::string_view name) const {
    const auto seed = hashName(name);
    return {seed.low ^ low, seed.high ^ high};
}

std::int64_t FeatureRandom::setDecorationSeed(std::int64_t worldSeed, int blockX, int blockZ) {
    setSeed(worldSeed);
    const auto nextLong = [&] { return (std::uint64_t(std::int64_t(bits(32))) << 32) + std::uint64_t(std::int64_t(bits(32))); };
    const auto a = nextLong() | 1, b = nextLong() | 1;
    const auto seed = std::int64_t((std::uint64_t(std::int64_t(blockX)) * a + std::uint64_t(std::int64_t(blockZ)) * b) ^ std::uint64_t(worldSeed));
    setSeed(seed);
    return seed;
}

int FeatureRandom::below(int bound) {
    if ((bound & (bound - 1)) == 0) return int(std::int64_t(bound) * bits(31) >> 31);
    for (;;) {
        const int value = bits(31), result = value % bound;
        if (std::int64_t(value) - result + (bound - 1) <= 0x7fffffff) return result;
    }
}

double FeatureRandom::nextDouble() {
    const auto upper = std::int64_t(bits(26)) << 27;
    return double(upper + bits(27)) * 1.1102230246251565E-16;
}

ImprovedNoise::ImprovedNoise(Random& random) {
    offsetX = random.nextDouble() * 256;
    offsetY = random.nextDouble() * 256;
    offsetZ = random.nextDouble() * 256;
    for (int i = 0; i < 256; ++i) order[std::size_t(i)] = std::uint8_t(i);
    for (int i = 0; i < 256; ++i) std::swap(order[std::size_t(i)], order[std::size_t(i + random.below(256 - i))]);
}

double ImprovedNoise::at(double x, double y, double z) const {
    static constexpr double gradients[16][3] = {{1, 1, 0}, {-1, 1, 0}, {1, -1, 0}, {-1, -1, 0}, {1, 0, 1}, {-1, 0, 1}, {1, 0, -1}, {-1, 0, -1},
                                                {0, 1, 1}, {0, -1, 1}, {0, 1, -1}, {0, -1, -1}, {1, 1, 0}, {0, -1, 1}, {-1, 1, 0}, {0, -1, -1}};
    x += offsetX, y += offsetY, z += offsetZ;
    const double floorX = std::floor(x), floorY = std::floor(y), floorZ = std::floor(z);
    const int cellX = int(std::int64_t(floorX)), cellY = int(std::int64_t(floorY)), cellZ = int(std::int64_t(floorZ));
    x -= floorX, y -= floorY, z -= floorZ;
    const auto pick = [&](int i) { return int(order[std::size_t(i & 255)]); };
    const auto dot = [&](int i, double a, double b, double c) {
        const auto& g = gradients[std::size_t(pick(i) & 15)];
        return g[0] * a + g[1] * b + g[2] * c;
    };
    const int a = pick(cellX), b = pick(cellX + 1);
    const int aa = pick(a + cellY), ab = pick(a + cellY + 1), ba = pick(b + cellY), bb = pick(b + cellY + 1);
    const double u = smooth(x), v = smooth(y), w = smooth(z);
    const double front = mix(v, mix(u, dot(aa + cellZ, x, y, z), dot(ba + cellZ, x - 1, y, z)), mix(u, dot(ab + cellZ, x, y - 1, z), dot(bb + cellZ, x - 1, y - 1, z)));
    const double back = mix(v, mix(u, dot(aa + cellZ + 1, x, y, z - 1), dot(ba + cellZ + 1, x - 1, y, z - 1)),
                            mix(u, dot(ab + cellZ + 1, x, y - 1, z - 1), dot(bb + cellZ + 1, x - 1, y - 1, z - 1)));
    return mix(w, front, back);
}

std::vector<NormalNoise::Octave> NormalNoise::octaves(Random& random, NoiseSettings const& settings) {
    const RandomFactory factory(random);
    const auto count = settings.amplitudes.size();
    std::vector<Octave> result;
    for (std::size_t i = 0; i < count; ++i) {
        if (settings.amplitudes[i] == 0) continue;
        const int octave = settings.firstOctave + int(i);
        auto stream = factory.named("octave_" + std::to_string(octave));
        // The lowest octave weighs 2^(n-1) / (2^n - 1), each next one half as much.
        const double weight = std::exp2(double(count) - 1) / (std::exp2(double(count)) - 1) / std::exp2(double(i));
        result.push_back({ImprovedNoise(stream), std::exp2(octave), settings.amplitudes[i], weight});
    }
    return result;
}

NormalNoise::NormalNoise(Random random, NoiseSettings const& settings) : first(octaves(random, settings)), second(octaves(random, settings)) {
    int lowest = 1 << 30, highest = -(1 << 30);
    for (int i = 0; i < int(settings.amplitudes.size()); ++i)
        if (settings.amplitudes[std::size_t(i)] != 0) lowest = std::min(lowest, i), highest = std::max(highest, i);
    factor = 0.16666666666666666 / (0.1 * (1 + 1.0 / (highest - lowest + 1)));
}

double NormalNoise::at(double x, double y, double z) const {
    const auto sum = [](std::vector<Octave> const& octaves, double x, double y, double z) {
        double total = 0;
        // PerlinNoise.getValue's order: amplitude * value * weight.
        for (const auto& octave : octaves)
            total += octave.amplitude * octave.noise.at(wrap(x * octave.frequency), wrap(y * octave.frequency), wrap(z * octave.frequency)) * octave.weight;
        return total;
    };
    constexpr double shift = 1.0181268882175227;
    return (sum(first, x, y, z) + sum(second, x * shift, y * shift, z * shift)) * factor;
}
}
