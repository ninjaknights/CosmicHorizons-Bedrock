#pragma once
#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

// Minecraft Java 1.20.1's world generation randomness and noise, so that the Cosmic Horizons
// terrain files give the same landscapes here.
namespace cosmos::worldgen {
struct Seed128 {
    std::uint64_t low, high;
};
Seed128 hashName(std::string_view name); // MD5, as Java seeds named noises.
std::uint64_t positionSeed(int x, int y, int z);

// Xoroshiro128++.
class Random {
public:
    Random(std::uint64_t low, std::uint64_t high);
    explicit Random(std::int64_t seed);
    std::uint64_t next();
    int below(int bound);
    float nextFloat() { return float(next() >> 40) * 5.9604645E-8f; }
    double nextDouble() { return double(next() >> 11) * 1.1102230246251565E-16; }

private:
    std::uint64_t low, high;
};

// Gives every position or name its own random stream.
class RandomFactory {
public:
    explicit RandomFactory(Random& random) : low(random.next()), high(random.next()) {}
    Random at(int x, int y, int z) const { return {positionSeed(x, y, z) ^ low, high}; }
    Random named(std::string_view name) const;

private:
    std::uint64_t low, high;
};

// The random stream features use: 48-bit style calls on top of Xoroshiro.
class FeatureRandom {
public:
    explicit FeatureRandom(std::int64_t seed) : random(seed) {}
    void setSeed(std::int64_t seed) { random = Random(seed); }
    std::int64_t setDecorationSeed(std::int64_t worldSeed, int blockX, int blockZ);
    void setFeatureSeed(std::int64_t decorationSeed, int index, int step) { setSeed(decorationSeed + index + 10000 * step); }
    int below(int bound);
    int between(int low, int high) { return below(high - low + 1) + low; }
    float nextFloat() { return float(bits(24)) * 5.9604645E-8f; }
    double nextDouble();

private:
    int bits(int count) { return int(random.next() >> (64 - count)); }
    Random random;
};

class ImprovedNoise {
public:
    explicit ImprovedNoise(Random& random);
    double at(double x, double y, double z) const;

private:
    double offsetX, offsetY, offsetZ;
    std::array<std::uint8_t, 256> order;
};

struct NoiseSettings {
    int firstOctave{};
    std::vector<double> amplitudes;
};

class NormalNoise {
public:
    NormalNoise(Random random, NoiseSettings const& settings);
    double at(double x, double y, double z) const;

private:
    struct Octave {
        ImprovedNoise noise;
        double frequency, amplitude, weight;
    };
    static std::vector<Octave> octaves(Random& random, NoiseSettings const& settings);
    std::vector<Octave> first, second;
    double factor;
};
}
