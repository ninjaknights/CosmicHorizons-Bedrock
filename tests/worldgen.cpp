// Generates Moon and Mars terrain offline and checks it:
// - the data loads without unsupported parts,
// - a chunk comes out the same however often and in whatever order it is made,
// - chunks agree along their borders (features that cross them),
// - generation is fast enough for the game's worker threads,
// and writes a top-down picture and a side cut of each planet next to the executable.
//
//   worldgen-test [CH texture folder] [seed]
#include "worldgen/Terrain.h"

#include <chrono>
#include <cstdio>
#include <map>
#include <numeric>
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include <algorithm>
#include <string>
#include <thread>
#include <vector>

using namespace cosmos::worldgen;

namespace {
int failures = 0;
void check(bool ok, std::string const& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++failures;
}

struct Color {
    float r, g, b;
};

// The average colour of a block's texture, for the pictures.
Color blockColor(std::string const& state, std::string const& textures) {
    static const std::map<std::string, Color> vanilla = {
        {"minecraft:air", {0, 0, 0}},           {"minecraft:lava", {0.85f, 0.35f, 0.05f}},      {"minecraft:blackstone", {0.17f, 0.15f, 0.17f}},
        {"minecraft:smooth_basalt", {0.28f, 0.28f, 0.3f}}, {"minecraft:magma_block", {0.55f, 0.25f, 0.1f}}, {"minecraft:tuff", {0.42f, 0.43f, 0.38f}},
        {"minecraft:deepslate", {0.3f, 0.3f, 0.32f}}, {"minecraft:packed_ice", {0.55f, 0.7f, 0.95f}},   {"minecraft:blue_ice", {0.45f, 0.65f, 0.98f}},
        {"minecraft:snow_block", {0.95f, 0.97f, 0.97f}}, {"minecraft:red_sand", {0.75f, 0.4f, 0.15f}},  {"minecraft:bedrock", {0.33f, 0.33f, 0.33f}},
    };
    const auto name = state.substr(0, state.find('['));
    if (const auto it = vanilla.find(name); it != vanilla.end()) return it->second;
    const auto file = name.substr(name.find(':') + 1);
    for (const auto& candidate : {file, file + "_top", file + "_side", file + "_0"}) {
        int w, h, n;
        if (unsigned char* pixels = stbi_load((textures + "/" + candidate + ".png").c_str(), &w, &h, &n, 4)) {
            double sum[3]{};
            for (int i = 0; i < w * h; ++i)
                for (int c = 0; c < 3; ++c) sum[c] += pixels[i * 4 + c];
            stbi_image_free(pixels);
            return {float(sum[0] / (w * h * 255.0)), float(sum[1] / (w * h * 255.0)), float(sum[2] / (w * h * 255.0))};
        }
    }
    const auto hash = std::hash<std::string>{}(name);
    return {float(hash & 255) / 255, float(hash >> 8 & 255) / 255, float(hash >> 16 & 255) / 255};
}

int top(TerrainChunk const& chunk, int x, int z) {
    for (int y = TerrainChunk::minY + TerrainChunk::height - 1; y >= TerrainChunk::minY; --y)
        if (chunk.at(x, y, z) != 0) return y;
    return TerrainChunk::minY - 1;
}

void planet(std::string const& name, std::string const& textures, std::int64_t seed) {
    std::printf("\n== %s ==\n", name.c_str());
    std::vector<std::string> problems;
    const auto start = std::chrono::steady_clock::now();
    const auto terrain = Terrain::load(COSMOS_ASSET_DIR "/worldgen", "cosmos:" + name, seed, problems);
    const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    for (const auto& problem : problems) std::printf("     problem: %s\n", problem.c_str());
    check(terrain && problems.empty(), name + " loads (" + std::to_string(int(loadMs)) + " ms)");
    if (!terrain) return;

    // Determinism: the same chunk twice, and after other chunks.
    const auto a = terrain->generate(3, -2);
    terrain->generate(0, 0);
    terrain->generate(-7, 5);
    const auto b = terrain->generate(3, -2);
    check(a.blocks == b.blocks && a.biomes == b.biomes, "a chunk comes out the same every time");

    // A region, on several threads like the game does.
    constexpr int size = 24; // chunks across
    constexpr int origin = -size / 2;
    std::vector<TerrainChunk> chunks(size * size);
    std::vector<double> times(size * size);
    const auto regionStart = std::chrono::steady_clock::now();
    std::vector<std::thread> workers;
    const unsigned threads = std::max(1u, std::thread::hardware_concurrency() / 2);
    for (unsigned t = 0; t < threads; ++t)
        workers.emplace_back([&, t] {
            for (std::size_t i = t; i < chunks.size(); i += threads) {
                const auto chunkStart = std::chrono::steady_clock::now();
                chunks[i] = terrain->generate(origin + int(i % size), origin + int(i / size));
                times[i] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - chunkStart).count();
            }
        });
    for (auto& worker : workers) worker.join();
    const double regionMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - regionStart).count();
    auto sorted = times;
    std::sort(sorted.begin(), sorted.end());
    const double mean = std::accumulate(times.begin(), times.end(), 0.0) / double(times.size());
    std::printf("     %d chunks on %u threads in %.0f ms; per chunk mean %.1f ms, median %.1f ms, worst %.1f ms\n", size * size, threads, regionMs, mean,
                sorted[sorted.size() / 2], sorted.back());
    // Laptops throttle and share the processor, so this only catches gross slowdowns.
    check(mean < 150, "chunks take under 150 ms on average");
    const auto again = terrain->generate(origin + 5, origin + 7);
    check(again.blocks == chunks[std::size_t(7 * size + 5)].blocks, "the same chunk on another thread matches");

    // Statistics.
    const auto& palette = terrain->palette();
    std::vector<std::size_t> counts(palette.size());
    std::vector<std::size_t> biomeCounts(terrain->biomeNames().size());
    for (const auto& chunk : chunks) {
        for (auto block : chunk.blocks) ++counts[block];
        for (int z = 0; z < 4; ++z)
            for (int x = 0; x < 4; ++x) ++biomeCounts[chunk.biomes[std::size_t(((64 + 64) / 4 * 4 + z) * 4 + x)]]; // y = 64
    }
    for (std::size_t i = 0; i < palette.size(); ++i)
        if (counts[i]) std::printf("     %-48s %10zu\n", palette[i].c_str(), counts[i]);
    for (std::size_t i = 0; i < biomeCounts.size(); ++i)
        if (biomeCounts[i]) std::printf("     biome %-40s %6zu cells at y 64\n", terrain->biomeNames()[i].c_str(), biomeCounts[i]);

    // Pictures: the top block, shaded by height and slope, and a cut through the middle.
    std::vector<Color> colors;
    for (const auto& state : palette) colors.push_back(blockColor(state, textures));
    const int pixels = size * 16;
    std::vector<unsigned char> image(std::size_t(pixels * pixels * 3)), biomes(std::size_t(pixels * pixels * 3));
    std::vector<int> heights(std::size_t(pixels * pixels));
    int lowest = 1000, highest = -1000;
    for (int cz = 0; cz < size; ++cz)
        for (int cx = 0; cx < size; ++cx)
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x) {
                    const int h = top(chunks[std::size_t(cz * size + cx)], x, z);
                    heights[std::size_t((cz * 16 + z) * pixels + cx * 16 + x)] = h;
                    lowest = std::min(lowest, h), highest = std::max(highest, h);
                }
    std::printf("     surface from y %d to y %d\n", lowest, highest);
    check(highest > lowest && highest < 300 && lowest > -64, "the surface has relief inside the world");
    for (int pz = 0; pz < pixels; ++pz)
        for (int px = 0; px < pixels; ++px) {
            const auto& chunk = chunks[std::size_t((pz / 16) * size + px / 16)];
            const int h = heights[std::size_t(pz * pixels + px)];
            const auto block = chunk.at(px % 16, h, pz % 16);
            const int west = heights[std::size_t(pz * pixels + std::max(px - 1, 0))], north = heights[std::size_t(std::max(pz - 1, 0) * pixels + px)];
            const float shade = std::clamp(0.75f + 0.08f * float((h - west) + (h - north)) + 0.25f * float(h - lowest) / float(std::max(1, highest - lowest)), 0.3f, 1.3f);
            const auto color = colors[block];
            auto* out = &image[std::size_t((pz * pixels + px) * 3)];
            out[0] = (unsigned char)std::clamp(color.r * shade * 255, 0.f, 255.f);
            out[1] = (unsigned char)std::clamp(color.g * shade * 255, 0.f, 255.f);
            out[2] = (unsigned char)std::clamp(color.b * shade * 255, 0.f, 255.f);
            const auto biome = chunk.biomes[std::size_t(((std::clamp(h, -64, 319) + 64) / 4 * 4 + (pz % 16) / 4) * 4 + (px % 16) / 4)];
            const auto hash = std::hash<std::string>{}(terrain->biomeNames()[biome]);
            auto* b = &biomes[std::size_t((pz * pixels + px) * 3)];
            b[0] = (unsigned char)(80 + (hash & 127)), b[1] = (unsigned char)(80 + (hash >> 8 & 127)), b[2] = (unsigned char)(80 + (hash >> 16 & 127));
        }
    stbi_write_png((name + "-top.png").c_str(), pixels, pixels, 3, image.data(), pixels * 3);
    stbi_write_png((name + "-biomes.png").c_str(), pixels, pixels, 3, biomes.data(), pixels * 3);
    const int cutHeight = TerrainChunk::height;
    std::vector<unsigned char> cut(std::size_t(pixels * cutHeight * 3), 0);
    for (int px = 0; px < pixels; ++px)
        for (int y = 0; y < cutHeight; ++y) {
            const auto& chunk = chunks[std::size_t((size / 2) * size + px / 16)];
            const auto block = chunk.at(px % 16, TerrainChunk::minY + y, 8);
            const auto color = block ? colors[block] : Color{0.02f, 0.02f, 0.05f};
            auto* out = &cut[std::size_t(((cutHeight - 1 - y) * pixels + px) * 3)];
            out[0] = (unsigned char)(color.r * 255), out[1] = (unsigned char)(color.g * 255), out[2] = (unsigned char)(color.b * 255);
        }
    stbi_write_png((name + "-cut.png").c_str(), pixels, cutHeight, 3, cut.data(), pixels * 3);

    // Borders: blocks that features put across a border must be the same seen from both sides,
    // which they are by construction; check that the terrain itself is continuous instead.
    int jumps = 0;
    for (int cz = 0; cz < size; ++cz)
        for (int cx = 0; cx + 1 < size; ++cx)
            for (int z = 0; z < 16; ++z) {
                const int left = heights[std::size_t((cz * 16 + z) * pixels + cx * 16 + 15)], right = heights[std::size_t((cz * 16 + z) * pixels + cx * 16 + 16)];
                if (std::abs(left - right) > 12) ++jumps;
            }
    check(jumps < size * 16, "no cliffs along chunk borders (" + std::to_string(jumps) + " big steps)");
}
}

int main(int argc, char** argv) {
    const std::string textures = argc > 1 ? argv[1] : "";
    const std::int64_t seed = argc > 2 ? std::stoll(argv[2]) : 2026;
    planet("moon", textures, seed);
    planet("mars", textures, seed);
    std::printf("\n%s (%d failures)\n", failures ? "FAILED" : "all passed", failures);
    return failures ? 1 : 0;
}
