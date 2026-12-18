#include "rendering/textures/PlanetAtlas.h"
#include "rendering/meshes/CubeFaces.h"
#include "rendering/textures/AccretionDisc.h"
#include "rendering/textures/CubeNet.h"
#include "rendering/textures/GalaxySky.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <fstream>
#include <iterator>
#include <optional>
#include <glm/geometric.hpp>
#include <glm/vec4.hpp>
#include <random>
#include <thread>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#include <stb_image.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace cosmos::atlas {
namespace {
constexpr int particleFace = 32;
using Color = glm::dvec3;

double hash(std::int64_t x, std::int64_t y, std::int64_t z, std::uint32_t seed) {
    auto key = std::uint32_t((x * 73856093) ^ (y * 19349663) ^ (z * 83492791) ^ seed);
    key = (key ^ (key >> 16)) * 0x45d9f3bu;
    key = (key ^ (key >> 16)) * 0x45d9f3bu;
    return double(key ^ (key >> 16)) / 0xffffffffu;
}

// Trilinear value noise sampled in 3D, so neighboring cube faces share every feature at their edge.
double noise(glm::dvec3 p, double frequency, std::uint32_t seed) {
    p *= frequency;
    const glm::dvec3 cellPos = glm::floor(p);
    glm::dvec3 w = p - cellPos;
    w = w * w * (3.0 - 2.0 * w);
    double result = 0;
    for (int i = 0; i < 8; ++i) {
        const int x = i & 1, y = (i >> 1) & 1, z = (i >> 2) & 1;
        const double sample = hash(std::int64_t(cellPos.x) + x, std::int64_t(cellPos.y) + y, std::int64_t(cellPos.z) + z, seed);
        result += sample * (x ? w.x : 1 - w.x) * (y ? w.y : 1 - w.y) * (z ? w.z : 1 - w.z);
    }
    return result;
}

template <std::size_t N>
Color palette(double value, std::array<double, N - 1> const& stops, std::array<Color, N> const& colors) {
    std::size_t i = 0;
    while (i < stops.size() && value >= stops[i]) ++i;
    return colors[i];
}

struct Crater {
    glm::dvec3 center;
    double radius;
};
std::vector<Crater> craters(std::uint32_t seed, std::size_t count) {
    std::mt19937 random(seed);
    std::normal_distribution<double> axis;
    std::uniform_real_distribution<double> size(0.05, 0.28);
    std::vector<Crater> result(count);
    for (auto& crater : result) {
        crater.center = glm::normalize(glm::dvec3(axis(random), axis(random), axis(random)));
        crater.radius = size(random) * size(random) * 3;
    }
    return result;
}

// Grey shade with sunken crater floors and bright rims.
double crateredShade(glm::dvec3 p, std::vector<Crater> const& list, double shade) {
    for (const auto& crater : list) {
        const double d = std::acos(std::clamp(glm::dot(p, crater.center), -1.0, 1.0)) / crater.radius;
        if (d < 0.82) shade -= 26 * (1 - d * d);
        else if (d < 1.08) shade += 18;
    }
    return shade;
}

Color surface(int kind, glm::dvec3 p) {
    const double broad = noise(p, 2.7, 42);
    const double detail = noise(p, 8, 91);
    const double grain = noise(p, 35, 338);
    const double height = .65 * broad + .24 * detail + .11 * grain;
    Color color;
    switch (kind) {
    case 0: { // Earth: oceans, continents, clouds and ice caps.
        color = palette<8>(height, {.32, .44, .485, .50, .56, .64, .71},
                           {Color{14, 43, 92}, {24, 68, 126}, {39, 113, 154}, {201, 184, 120},
                            {94, 148, 93}, {59, 117, 82}, {118, 125, 85}, {174, 163, 129}});
        const double cloud = noise(p, 5.5, 415) + .24 * detail;
        if (cloud > .87) color = {202, 218, 221};
        if (std::abs(p.y) + .12 * detail > .96 || cloud > .98) color = {228, 237, 230};
        break;
    }
    case 1: { // Jupiter: cream zones, brown belts and the Great Red Spot.
        const double storm = std::exp(-(std::pow(p.x - .34, 2) / .05 + std::pow(p.y + .22, 2) / .012 + std::pow(p.z + .91, 2) / .05));
        const double belts = std::sin(34 * p.y + 3 * broad + .65 * detail + 4 * storm) + .4 * std::sin(61 * p.y + 3 * detail);
        color = palette<6>(belts, {-.85, -.28, .18, .61, .95},
                           {Color{128, 86, 64}, {160, 112, 80}, {196, 156, 118}, {222, 196, 160}, {238, 222, 196}, {246, 236, 218}});
        if (storm > .3) color = storm > .7 ? Color{196, 96, 68} : Color{214, 140, 104};
        break;
    }
    case 2: { // Mercury: dark, brownish grey and densely cratered.
        static const auto list = craters(2203, 80);
        const double shade = crateredShade(p, list, 92 + 44 * broad + 22 * detail);
        color = Color(shade * 1.06, shade, shade * 0.9);
        break;
    }
    case 3: { // Moon: grey highlands, dark maria and craters.
        static const auto list = craters(7319, 46);
        double shade = 124 + 40 * broad + 22 * detail;
        if (noise(p, 1.9, 515) > .58) shade -= 42;
        shade = crateredShade(p, list, shade);
        color = Color(shade * 1.02, shade, shade * 0.96);
        break;
    }
    case 5: { // Venus: featureless sulphur-yellow clouds with soft swirls.
        const double swirl = noise(p + glm::dvec3(0, .3 * std::sin(6 * p.y), 0), 3.5, 606);
        const double band = .5 + .5 * std::sin(9 * p.y + 5 * broad + 2 * detail);
        color = glm::mix(Color{205, 165, 98}, Color{246, 229, 186}, std::clamp(.35 * band + .65 * swirl, 0.0, 1.0));
        return color * (.97 + .05 * grain);
    }
    case 6: // Mars: rust plains, dark regions and white polar caps.
        color = palette<5>(height, {.42, .5, .58, .66},
                           {Color{98, 52, 38}, {140, 70, 45}, {182, 98, 60}, {206, 132, 86}, {222, 165, 118}});
        if (std::abs(p.y) + .08 * detail > .93) color = {236, 228, 220};
        break;
    case 7: { // Saturn: soft pale-gold bands.
        const double belts = std::sin(26 * p.y + 1.6 * broad + .4 * detail) + .35 * std::sin(57 * p.y + 2 * detail);
        color = palette<5>(belts, {-.7, -.1, .4, .9},
                           {Color{168, 134, 88}, {192, 160, 108}, {214, 186, 134}, {229, 207, 158}, {240, 224, 182}});
        break;
    }
    case 8: // Uranus: almost featureless pale cyan.
        color = Color{164, 214, 222} * (.95 + .05 * std::sin(14 * p.y + broad));
        return color * (.97 + .05 * grain);
    case 9: { // Neptune: deep blue bands, a dark spot and bright cirrus streaks.
        const double belts = std::sin(18 * p.y + 2.5 * broad + detail);
        color = glm::mix(Color{44, 78, 182}, Color{86, 132, 226}, .5 + .3 * belts);
        const double spot = std::exp(-(std::pow(p.x + .5, 2) / .03 + std::pow(p.y + .3, 2) / .01 + std::pow(p.z - .8, 2) / .05));
        if (spot > .6) color = {30, 48, 128};
        if (noise(p, 9, 909) > .8 && std::abs(p.y + .15) < .2) color = {220, 232, 245};
        break;
    }
    case 10: { // Europa: pale ice crossed by brownish cracks.
        const double crack = std::abs(noise(p, 6, 1010) - .5) + .3 * std::abs(noise(p, 15, 1011) - .5);
        color = glm::mix(Color{150, 110, 80}, Color{232, 226, 214}, std::clamp(crack * 9 - .1, 0.0, 1.0));
        break;
    }
    case 11: // Titan: an orange haze with faint darker bands.
        color = glm::mix(Color{170, 110, 40}, Color{218, 160, 72}, .5 + .3 * std::sin(10 * p.y + 2 * broad));
        break;
    case 12: { // Pluto: beige plains, dark reddish regions and a bright heart.
        const double heart = std::exp(-(std::pow(p.x - .6, 2) + std::pow(p.y + .1, 2) + std::pow(p.z - .7, 2)) / .12);
        color = palette<4>(height, {.42, .52, .62}, {Color{96, 66, 52}, {150, 112, 86}, {196, 168, 138}, {222, 206, 186}});
        if (heart > .5) color = {236, 226, 214};
        break;
    }
    case 13: // City lights: none without the map.
        return Color{0, 0, 0};
    default: { // Sun: granulated, emissive.
        const double cells = noise(p, 18, 77) * .6 + noise(p, 46, 78) * .4;
        color = glm::mix(Color{255, 186, 92}, Color{255, 246, 214}, std::clamp(cells * 1.4 - .1 + .2 * broad, 0.0, 1.0));
        return color;
    }
    }
    return color * (.91 + .15 * grain);
}

// Granulated star surface between the halo and core colours of its temperature.
Color starSurface(glm::dvec3 p, StarColors const& colors) {
    const double broad = noise(p, 2.7, 42);
    const double cells = noise(p, 18, 77) * .6 + noise(p, 46, 78) * .4;
    const Color dark = glm::mix(colors.halo, colors.rim, 0.5) * 255.0, light = colors.core * 255.0;
    return glm::mix(dark, light, std::clamp(cells * 1.4 - .1 + .2 * broad, 0.0, 1.0));
}

// Procedural stand-ins for missing planet textures, by body id.
int surfaceKind(std::string_view id) {
    constexpr std::pair<std::string_view, int> kinds[] = {{"earth", 0}, {"jupiter", 1}, {"mercury", 2}, {"moon", 3}, {"venus", 5},
                                                          {"mars", 6}, {"saturn", 7}, {"uranus", 8}, {"neptune", 9}, {"europa", 10},
                                                          {"titan", 11}, {"pluto", 12}, {"j1407b", 7}, {"boreas", 10}, {"erebus", 0}};
    for (const auto& [name, kind] : kinds)
        if (name == id) return kind;
    return 3;
}

glm::dvec4 proceduralRing(double u) {
    const double band = .72 + .18 * std::sin(u * 47) + .1 * std::sin(u * 131 + 1.3) + .12 * (noise({u * 9, 0.5, 0.5}, 4, 12) - .5);
    return {214 * band, 192 * band, 152 * band, 255 * std::clamp(band, 0.0, 1.0)};
}

// An RGBA map, box-downscaled on load: a 4x2 cube net for planets, a 1-texel-high strip for rings.
struct Map {
    int width = 0, height = 0;
    std::vector<glm::dvec4> texels;
    // Bilinear sample inside the rectangle [x0, x0 + w) x [y0, y0 + h), clamped to it so
    // neighbouring net cells never bleed in. x, y are texel coordinates, centers at +0.5.
    glm::dvec4 bilinear(double x, double y, int x0 = 0, int y0 = 0, int w = 0, int h = 0) const {
        if (w == 0) w = width, h = height;
        const auto at = [&](int i, int j) {
            i = std::clamp(i, x0, x0 + w - 1), j = std::clamp(j, y0, y0 + h - 1);
            return texels[std::size_t(j) * width + i];
        };
        x -= 0.5, y -= 0.5;
        const int i = int(std::floor(x)), j = int(std::floor(y));
        const double fx = x - i, fy = y - j;
        return glm::mix(glm::mix(at(i, j), at(i + 1, j), fx), glm::mix(at(i, j + 1), at(i + 1, j + 1), fx), fy);
    }
};

std::optional<Map> loadMap(std::filesystem::path const& file, int maxWidth) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    int w = 0, h = 0, channels = 0;
    unsigned char* data = stbi_load_from_memory(bytes.data(), int(bytes.size()), &w, &h, &channels, 4);
    if (!data) return std::nullopt;
    const int factor = std::max(1, w / maxWidth);
    Map map{std::max(1, w / factor), std::max(1, h / factor), {}};
    map.texels.resize(std::size_t(map.width) * map.height);
    const int fy = std::max(1, h / map.height);
    for (int y = 0; y < map.height; ++y) {
        for (int x = 0; x < map.width; ++x) {
            glm::dvec4 sum(0);
            for (int j = 0; j < fy; ++j)
                for (int i = 0; i < factor; ++i) {
                    const unsigned char* t = data + (std::size_t(y * fy + j) * w + (x * factor + i)) * 4;
                    sum += glm::dvec4(t[0], t[1], t[2], t[3]);
                }
            map.texels[std::size_t(y) * map.width + x] = sum / double(fy * factor);
        }
    }
    stbi_image_free(data);
    return map;
}

// Cosmic Horizons planet textures are cube nets (see CubeNet.h).
glm::dvec4 sampleNet(Map const& map, glm::dvec3 p) {
    const auto n = netPoint(p);
    const int column = n.column, row = n.row;
    const double s = n.s, t = n.t;
    const int w = map.width / 4, h = map.height / 2;
    // Texel centers run edge to edge, matching how the atlas maps its own cells.
    return map.bilinear(column * w + 0.5 + s * (w - 1), row * h + 0.5 + t * (h - 1), column * w, row * h, w, h);
}

}


Layout layout(StarSystem const& system) {
    Layout result;
    const std::size_t count = system.bodies.size();
    result.surface.assign(count, -1), result.night.assign(count, -1), result.clouds.assign(count, -1);
    result.rings.resize(count), result.particles.resize(count), result.disc.resize(count);
    int row = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& body = system.bodies[i];
        if (body.kind != BodyKind::BlackHole) result.surface[i] = row++;
        if (!body.night.empty()) result.night[i] = row++;
        if (body.clouds) result.clouds[i] = row++;
    }
    // Shared cells fill rows after the bodies.
    int next = 0;
    const auto take = [&] { return Cell{next % columns, row + next++ / columns}; };
    result.white = take(), result.ghost = take(), result.core = take();
    for (std::size_t i = 0; i < count; ++i) {
        if (system.bodies[i].kind == BodyKind::BlackHole && system.bodies[i].accretion) result.disc[i] = take();
        for (std::size_t r = 0; r < system.bodies[i].rings.size(); ++r) result.rings[i].push_back(take());
        if (std::any_of(system.bodies[i].rings.begin(), system.bodies[i].rings.end(), [](Ring const& r) { return bool(r.particles); })) result.particles[i] = take();
    }
    result.skyRow = row + (next + columns - 1) / columns;
    result.rows = result.skyRow + skyRows;
    return result;
}

glm::vec2 uv(Layout const& layout, Cell at, glm::dvec2 local) {
    const auto pixel = glm::dvec2(at.column, at.row) * double(cell) + 0.5 + local * double(cell - 1);
    return glm::vec2(pixel / glm::dvec2(width, layout.height()));
}

// The cell holds the 96 x 64 picture of 32-texel faces, and beside it the same at a quarter.
glm::vec2 particleUv(Layout const& layout, Cell at, int face, glm::dvec2 local, int coarse) {
    const double size = coarse ? particleFace / 4 : particleFace;
    const auto pixel = glm::dvec2(at.column, at.row) * double(cell) + glm::dvec2(coarse ? 3 * particleFace : 0, 0) +
                       glm::dvec2(face % 3, face / 3) * size + 0.5 + local * (size - 1);
    return glm::vec2(pixel / glm::dvec2(width, layout.height()));
}

glm::vec2 skyUv(Layout const& layout, int face, glm::dvec2 local) {
    const auto pixel = glm::dvec2(skyFaceX(face), skyFaceY(layout, face)) + 0.5 + local * double(skyFace - 1);
    return glm::vec2(pixel / glm::dvec2(width, layout.height()));
}

static glm::vec4 along(std::vector<glm::vec4> const& texels, double fraction) {
    if (texels.empty()) return glm::vec4(0);
    const double x = std::clamp(fraction, 0.0, 1.0) * double(texels.size() - 1);
    const auto low = std::size_t(x);
    const auto high = std::min(low + 1, texels.size() - 1);
    return glm::mix(texels[low], texels[high], float(x - double(low)));
}
glm::vec4 RingProfile::at(double fraction) const { return along(texels, fraction); }
glm::vec4 RingProfile::sharp(double fraction) const { return along(strip, fraction); }

GeneratedAtlas generate(StarSystem const& system, std::filesystem::path const& textureRoot) {
    GeneratedAtlas result;
    result.system = system.id;
    result.layout = layout(system);
    const auto& layout = result.layout;
    const std::size_t count = system.bodies.size();
    if (layout.rows > maxRows) {
        result.missing.push_back(system.id + " needs " + std::to_string(layout.rows) + " atlas rows, more than " + std::to_string(maxRows));
        return result;
    }
    auto& image = result.pixels;
    image.assign(std::size_t(width) * layout.height() * 4, 0);
    const auto put = [&](int px, int py, glm::dvec4 rgba) {
        const auto i = (std::size_t(py) * width + px) * 4;
        for (int c = 0; c < 4; ++c) image[i + c] = std::uint8_t(std::clamp(std::lround(rgba[c]), 0l, 255l));
    };
    const auto load = [&](std::string const& relative, int maxWidth) -> std::optional<Map> {
        if (textureRoot.empty() || relative.empty()) return std::nullopt;
        auto map = loadMap(textureRoot / relative, maxWidth);
        if (!map) result.missing.push_back(relative);
        return map;
    };
    // Fills one cube-face row, texel by texel, from a direction-to-color function.
    const auto faces = [&](int row, auto&& color) {
        for (int face = 0; face < 6; ++face)
            for (int y = 0; y < cell; ++y)
                for (int x = 0; x < cell; ++x)
                    put(face * cell + x, row * cell + y, color(cubePoint(cubeFaces[face], x / double(cell - 1), y / double(cell - 1))));
    };

    BlackBody gradient;
    if (const auto strip = load("universe/misc/temperature.png", 1024)) {
        std::vector<glm::dvec3> texels;
        for (int x = 0; x < strip->width; ++x) texels.push_back(glm::dvec3(strip->texels[std::size_t(x)]) / 255.0);
        gradient = BlackBody(std::move(texels));
    } else {
        gradient = BlackBody::approximate();
    }
    result.stars.resize(count), result.discs.resize(count), result.rings.resize(count), result.particles.resize(count, glm::dvec3(1));
    for (std::size_t i = 0; i < count; ++i) {
        result.stars[i] = starColors(gradient, system.bodies[i].temperature);
        result.discs[i] = discColors(gradient, system.bodies[i].temperature);
    }

    auto& lattice = result.lattice;
    const bool anyClouds = std::any_of(system.bodies.begin(), system.bodies.end(), [](Body const& b) { return bool(b.clouds); });
    if (anyClouds) {
        if (const auto map = load("universe/misc/cloud_lattice.png", 256); map && map->width == 256 && map->height == 256)
            for (const auto& texel : map->texels) lattice.texels.push_back(texel / 255.0);
    }

    for (std::size_t i = 0; i < count; ++i) {
        const auto& body = system.bodies[i];
        if (layout.surface[i] >= 0) {
            if (body.kind == BodyKind::Star) {
                faces(layout.surface[i], [&](glm::dvec3 p) { return glm::dvec4(starSurface(glm::normalize(p), result.stars[i]), 255); });
            } else {
                // Net cells are downscaled to the atlas cell size.
                const auto map = load(body.albedo, 4 * cell);
                const int kind = surfaceKind(body.id);
                faces(layout.surface[i], [&](glm::dvec3 p) {
                    return map ? glm::dvec4(glm::dvec3(sampleNet(*map, p)), 255) : glm::dvec4(surface(kind, glm::normalize(p)), 255);
                });
            }
        }
        if (layout.night[i] >= 0) {
            const auto map = load(body.night, 4 * cell);
            faces(layout.night[i], [&](glm::dvec3 p) { return map ? glm::dvec4(glm::dvec3(sampleNet(*map, p)), 255) : glm::dvec4(0, 0, 0, 255); });
        }
        if (layout.clouds[i] >= 0) {
            const auto& cloud = *body.clouds;
            // Thin edges sit a little darker than dense middles (cloud.fsh); cover is capped by the colour's alpha.
            faces(layout.clouds[i], [&](glm::dvec3 p) {
                const double cover = clouds::density(lattice, p, cloud, 0.5);
                const glm::dvec3 rgb = glm::dvec3(cloud.color) * (0.78 + 0.22 * cover) * 255.0;
                return glm::dvec4(rgb, std::min(cover, cloud.color.a) * 255);
            });
        }
        if (layout.disc[i].valid()) {
            const auto& accretion = *body.accretion;
            const double extent = disc::volume(accretion);
            const auto at = layout.disc[i];
            for (int y = 0; y < cell; ++y)
                for (int x = 0; x < cell; ++x) {
                    // The cell spans the disc plane [-volume, volume]^2: x along local x, y along local z.
                    const glm::dvec2 p((x / double(cell - 1) * 2 - 1) * extent, (y / double(cell - 1) * 2 - 1) * extent);
                    const auto color = disc::color(p, accretion, result.discs[i]);
                    put(at.column * cell + x, at.row * cell + y, glm::dvec4(glm::min(color, 1.0) * 255.0, 255));
                }
        }
        for (std::size_t r = 0; r < body.rings.size(); ++r) {
            const auto strip = load(body.rings[r].texture, 4096);
            RingProfile profile;
            const auto at = layout.rings[i][r];
            for (int x = 0; x < cell; ++x) {
                const double u = x / double(cell - 1);
                // The ring strip runs from the inner to the outer edge; its alpha opens the gaps.
                const glm::dvec4 texel = strip ? strip->bilinear(u * (strip->width - 1) + 0.5, 0.5) : proceduralRing(u);
                profile.texels.push_back(glm::vec4(texel / 255.0));
                for (int y = 0; y < cell; ++y) put(at.column * cell + x, at.row * cell + y, texel);
            }
            if (strip)
                for (int x = 0; x < strip->width; ++x) profile.strip.push_back(glm::vec4(strip->texels[std::size_t(x)] / 255.0));
            else profile.strip = profile.texels;
            for (const auto& texel : profile.strip) profile.meanAlpha += texel.a / float(profile.strip.size());
            result.rings[i].push_back(std::move(profile));
        }
        if (layout.particles[i].valid()) {
            const auto ring = std::find_if(body.rings.begin(), body.rings.end(), [](Ring const& r) { return bool(r.particles); });
            auto map = load(ring->particles->texture, 3 * particleFace);
            if (map && (map->width != 3 * particleFace || map->height != 2 * particleFace)) map.reset();
            const auto at = layout.particles[i];
            const auto face = [&](int x, int y) { return map ? glm::dvec4(glm::dvec3(map->texels[std::size_t(y) * std::size_t(map->width) + std::size_t(x)]), 255) : glm::dvec4(210, 210, 210, 255); };
            glm::dvec3 sum(0);
            for (int y = 0; y < 2 * particleFace; ++y)
                for (int x = 0; x < 3 * particleFace; ++x) {
                    put(at.column * cell + x, at.row * cell + y, face(x, y));
                    sum += glm::dvec3(face(x, y));
                }
            result.particles[i] = sum / (6.0 * particleFace * particleFace * 255);
            for (int y = 0; y < 2 * particleFace / 4; ++y)
                for (int x = 0; x < 3 * particleFace / 4; ++x) {
                    glm::dvec4 mean(0);
                    for (int k = 0; k < 16; ++k) mean += face(x * 4 + k % 4, y * 4 + k / 4) / 16.0;
                    put(at.column * cell + 3 * particleFace + x, at.row * cell + y, mean);
                }
        }
    }

    for (int y = 0; y < cell; ++y)
        for (int x = 0; x < cell; ++x) put(layout.white.column * cell + x, layout.white.row * cell + y, glm::dvec4(255));
    // Lens flare sprites: the atlas's second and third 1024-texel cells, red channel as brightness.
    const auto flare = load("universe/misc/flare_atlas.png", 3 * cell);
    for (const auto [source, target] : {std::pair{1, layout.ghost}, std::pair{2, layout.core}})
        for (int y = 0; y < cell; ++y)
            for (int x = 0; x < cell; ++x) {
                const double value = flare && flare->width == 3 * cell ? flare->texels[std::size_t(std::min(y, flare->height - 1)) * flare->width + source * cell + x].r : 0;
                put(target.column * cell + x, target.row * cell + y, glm::dvec4(value, value, value, 255));
            }

    // Skybox faces. The bake marches a noise galaxy per texel, so rows are shared out to threads.
    const auto galaxy = sky::prepare(system.sky);
    std::atomic<int> next = 0;
    const auto bake = [&] {
        for (int line; (line = next++) < 6 * skyFace;) {
            const int face = line / skyFace, y = line % skyFace;
            for (int x = 0; x < skyFace; ++x) {
                const auto direction = cubePoint(cubeFaces[face], x / double(skyFace - 1), y / double(skyFace - 1));
                put(skyFaceX(face) + x, skyFaceY(layout, face) + y, glm::dvec4(glm::dvec3(sky::color(direction, galaxy)) * 255.0, 255));
            }
        }
    };
    std::vector<std::thread> workers(std::max(1u, std::thread::hardware_concurrency()) - 1);
    for (auto& worker : workers) worker = std::thread(bake);
    bake();
    for (auto& worker : workers) worker.join();
    return result;
}
}
