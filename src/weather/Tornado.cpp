#include "weather/Tornado.h"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#include <stb_image.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <tuple>

namespace cosmos::storm {
namespace {
constexpr double tau = glm::two_pi<double>();
// storm.vsh
constexpr double inflate = 0.5, wild = 0.4, bottomPush = 0.3, thickness = 1.25, topGrow = 3, minReach = 0.55, minBody = 0.8, minStretch = 0.05,
                 leanBend = 1.6;
// TornadoRenderer
constexpr double shellScale = 1.05, spinRate = 0.0314, seedTurn = 0.6, sinkStart = 0.985, bodyAlpha = 0.8;
const glm::dvec3 flashBase(0.72, 0.66, 0.92);
// Where the body is solid: below it fades into the ground, above it dissolves.
constexpr double solidFrom = 0.12, solidTo = 0.94;

double smoothstep(double a, double b, double x) { return smooth((x - a) / (b - a)); }
double fract(double x) { return x - std::floor(x); }

// storm.fsh hash, on the bits of the float.
double hash(float seed) {
    auto bits = std::bit_cast<std::uint32_t>(seed);
    bits ^= bits >> 16;
    bits *= 0x7feb352du;
    bits ^= bits >> 15;
    bits *= 0x846ca68bu;
    bits ^= bits >> 16;
    return double(bits) / 4294967296.0;
}

double sampleNoise(Art const& art, double u, double v) {
    const double x = fract(u) * noiseSize - 0.5, y = fract(v) * noiseSize - 0.5;
    const double x0 = std::floor(x), y0 = std::floor(y), fx = x - x0, fy = y - y0;
    const auto at = [&](int ix, int iy) {
        ix = (ix + noiseSize) % noiseSize, iy = (iy + noiseSize) % noiseSize;
        return art.noise[std::size_t(iy) * noiseSize + std::size_t(ix)] / 255.0;
    };
    const int ix = int(x0), iy = int(y0);
    return glm::mix(glm::mix(at(ix, iy), at(ix + 1, iy), fx), glm::mix(at(ix, iy + 1), at(ix + 1, iy + 1), fx), fy);
}

// The models are curves with a round section: u runs up the funnel, v around it.
bool loadModel(std::filesystem::path const& file, Model& model) {
    std::ifstream in(file);
    if (!in) return false;
    std::vector<glm::dvec3> positions, normals;
    std::vector<glm::dvec2> uvs;
    std::map<std::tuple<int, int, int>, int> known;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream words(line);
        std::string kind;
        words >> kind;
        glm::dvec3 v(0);
        if (kind == "v" && words >> v.x >> v.y >> v.z) positions.push_back(v);
        else if (kind == "vn" && words >> v.x >> v.y >> v.z) normals.push_back(v);
        else if (kind == "vt" && words >> v.x >> v.y) uvs.emplace_back(v.x, v.y);
        else if (kind == "f") {
            std::array<int, 4> quad{};
            int count = 0;
            for (std::string word; count < 4 && words >> word; ++count) {
                int p = 0, t = 0, n = 0;
                if (sscanf_s(word.c_str(), "%d/%d/%d", &p, &t, &n) != 3 || p < 1 || t < 1 || n < 1 || p > int(positions.size()) ||
                    t > int(uvs.size()) || n > int(normals.size()))
                    return false;
                const auto [it, fresh] = known.try_emplace({p, t, n}, int(model.corners.size()));
                if (fresh)
                    model.corners.push_back({positions[std::size_t(p - 1)], uvs[std::size_t(t - 1)], glm::normalize(normals[std::size_t(n - 1)])});
                quad[std::size_t(count)] = it->second;
            }
            if (count < 3) return false;
            if (count == 3) quad[3] = quad[2];
            model.quads.push_back(quad);
        }
    }
    model.top = 0;
    for (const auto& p : positions) model.top = std::max(model.top, p.y);
    return !model.quads.empty() && model.top > 0;
}

// storm.fsh flashLayer and lightningGlow.
double flashLayer(FunnelDraw const& f, double time, double h, double u, double noise, int layer) {
    const double slotLength = 6.5 * (0.45 + 0.3 * layer), duration = 2.2 * (1 - 0.2 * layer);
    const double shifted = time + f.phase * 4.7 + layer * 9.13;
    const float key = float(std::floor(shifted / slotLength) + double(f.phase) * 17 + layer * 101.0);
    if (hash(key + 0.123f) > f.flash * (1 - 0.25 * layer)) return 0;
    const double strikeAt = hash(key + 5.711f) * (1 - duration / slotLength);
    const double t = (fract(shifted / slotLength) - strikeAt) * (slotLength / duration);
    if (t < 0 || t > 1) return 0;
    const double distanceH = std::abs(h - hash(key + 11.91f)) / (0.13 * (0.7 + hash(key + 31.3f)));
    const double seam = fract(u - hash(key + 23.47f));
    const double distanceU = std::min(seam, 1 - seam) / (0.16 * (0.7 + hash(key + 41.9f)));
    double shape = (1 - smoothstep(0.45, 1, distanceH)) * (1 - smoothstep(0.45, 1, distanceU));
    if (hash(key + 3.77f) < 0.22) shape = std::max(shape, smoothstep(0.35, 0.95, h) * 0.8);
    return shape * glm::mix(0.55, 1.0, noise) * smoothstep(0, 0.3, t) * (1 - smoothstep(0.45, 1, t)) * 0.55;
}

double touchOf(FunnelDraw const& f) { return smoothstep(0.94, 0.995, f.life.reach); }
double dustOf(FunnelDraw const& f) { return f.kind == Kind::Twister ? 0 : 1; }
glm::dvec3 flashColor(FunnelDraw const& f) {
    const double peak = std::max(1.0, double(std::max(f.tint.x, std::max(f.tint.y, f.tint.z))));
    return glm::mix(flashBase, glm::dvec3(f.tint) / peak, 0.3);
}
double daylightOf(Daylight const& sun) { return 0.9 - sun.stars; }

struct Placed {
    glm::dvec3 position, normal;
    double h;
};
// storm.vsh, relative to the funnel's ground point.
Placed place(FunnelDraw const& f, Art const& art, Model const& model, Model::Corner const& corner, double ticks, bool shell) {
    const auto& type = storm::type(f.kind);
    const double seconds = ticks / 20, reach = f.life.reach, seed = f.phase;
    const double width = type.width * (shell ? shellScale : 1.0), height = type.height + type.sink();
    const double h = std::clamp(corner.position.y / model.top, 0.0, 1.0);
    const double held = glm::mix(1 - reach, 1.0, h), stretch = std::max(reach, minStretch);
    const double base = thickness * glm::mix(minReach, 1.0, reach) * glm::mix(minBody, 1.0, double(f.life.thin));
    const double grow = base * (1 + topGrow * h * h), slope = base * topGrow * 2 * h / height;
    const glm::dvec2 offset = glm::dvec2(corner.position.x, corner.position.z) * width;
    const double stretchY = height / model.top;
    // The normal matrix of the scaled model, then of the flare.
    glm::dvec3 n = glm::normalize(corner.normal / glm::dvec3(width, stretchY, width));
    n = glm::normalize(glm::dvec3(n.x / grow, (n.y - slope * (offset.x * n.x + offset.y * n.z) / grow) / stretch, n.z / grow));
    const double u = corner.uv.x + seed * 0.137;
    const double a = sampleNoise(art, u, corner.uv.y + seconds / 50), b = sampleNoise(art, u, corner.uv.y + seconds / 25);
    const double raw = shell ? a * 9.2 + b * 8.2 : a * 8.5 + b * 7.2, mean = shell ? 8.7 : 7.85;
    const double push = (mean * inflate + (raw - mean) * wild) * glm::mix(bottomPush, 1.0, h);
    const glm::dvec2 pushed = offset * grow + glm::dvec2(n.x, n.z) * push;
    const double spin = std::fmod(f.age * type.spin * spinRate + seed * seedTurn, tau), c = std::cos(spin), s = std::sin(spin);
    const double sink = type.sink() * smooth((reach - sinkStart) / (1 - sinkStart));
    const double bend = std::pow(held, leanBend) * height;
    return {{pushed.x * c - pushed.y * s + f.lean.x * bend, held * height - sink + n.y * push, pushed.x * s + pushed.y * c + f.lean.y * bend},
            {n.x * c - n.z * s, n.y, n.x * s + n.z * c},
            h};
}
}

std::optional<Art> loadArt(std::filesystem::path const& models, std::filesystem::path const& noise) {
    Art art;
    if (!loadModel(models / "twister.obj", art.twister) || !loadModel(models / "tornado.obj", art.tornado)) return std::nullopt;
    std::ifstream in(noise, std::ios::binary);
    const std::vector<char> bytes(std::istreambuf_iterator<char>(in), {});
    int width = 0, height = 0, channels = 0;
    auto* pixels = stbi_load_from_memory(reinterpret_cast<stbi_uc const*>(bytes.data()), int(bytes.size()), &width, &height, &channels, 1);
    if (!pixels) return std::nullopt;
    const int step = width / noiseSize;
    const bool fits = width == height && step >= 1 && step * noiseSize == width;
    if (fits) {
        art.noise.resize(std::size_t(noiseSize) * noiseSize);
        for (int y = 0; y < noiseSize; ++y)
            for (int x = 0; x < noiseSize; ++x) {
                int total = 0;
                for (int j = 0; j < step; ++j)
                    for (int i = 0; i < step; ++i) total += pixels[std::size_t(y * step + j) * std::size_t(width) + std::size_t(x * step + i)];
                art.noise[std::size_t(y) * noiseSize + std::size_t(x)] = std::uint8_t((total + step * step / 2) / (step * step));
            }
    }
    stbi_image_free(pixels);
    return fits ? std::optional(std::move(art)) : std::nullopt;
}

glm::dvec4 shade(FunnelDraw const& f, Art const& art, Daylight const& sun, glm::dvec2 uv, double h, double light, double facing, double seconds,
                 bool shell) {
    const double top = 1 - smoothstep(solidTo, 1, h), tip = smoothstep(0, solidFrom, h), day = daylightOf(sun), appear = f.life.fade;
    const double coarse = sampleNoise(art, uv.x + f.phase * 0.137, uv.y + seconds / 50);
    const double fine = sampleNoise(art, uv.x * 3 + f.phase, uv.y * 2 + seconds / 18);
    const double density = glm::mix(coarse, fine, 0.35), touch = touchOf(f);
    const glm::dvec3 tint(f.tint);
    const double streaks = 0.82 + 0.18 * std::sin((uv.x * 9 + h * 6) * tau);
    glm::dvec3 color = tint * (density * day * streaks * (0.2 + 0.8 * light));
    const glm::dvec3 dust = glm::dvec3(f.ground) * tint * (day * (0.6 + density * 0.8));
    const double skirt = (1 - smoothstep(0, 0.12, h)) * touch;
    color = glm::mix(color, dust, skirt * 0.75 * dustOf(f));
    color = glm::mix(color, dust, (1 - tip) * touch);
    color = glm::mix(color, glm::dvec3(sun.sky), smoothstep(0.7, 1, h) * 0.75);
    double flash = f.strike * 0.55 * coarse;
    if (f.flash > 0)
        for (int layer = 0; layer < 3; ++layer) flash = std::max(flash, flashLayer(f, seconds, h, uv.x, coarse, layer));
    color = glm::mix(color, flashColor(f), std::clamp(flash, 0.0, 1.0));
    double alpha = tip;
    if (shell) alpha = glm::mix(density * bodyAlpha * glm::mix(0.55, 1.0, smoothstep(0, 0.6, facing)), bodyAlpha, skirt * 0.5 * dustOf(f)) * top * tip * appear;
    return {color, alpha};
}

void buildFunnel(FunnelDraw const& f, Art const& art, Daylight const& sun, glm::dvec3 eye, double ticks, int slot, FunnelMesh& out) {
    if (f.life.fade <= 0.002f || f.life.reach <= 0.002f) return;
    const auto& model = art.of(f.kind);
    const glm::dvec3 base = f.base - eye;
    const double wrapped = std::fmod(ticks / 20, 900.0);
    const auto time = std::uint32_t(wrapped / 900 * 65536) & 0xffff;
    const bool present = f.life.fade > 0.995f;

    struct Face {
        std::array<SceneVertex, 3> corners;
        double distance;
    };
    const auto sorted = [](std::vector<Face>& faces, std::vector<SceneVertex>& to) {
        std::sort(faces.begin(), faces.end(), [](auto const& a, auto const& b) { return a.distance > b.distance; });
        for (const auto& face : faces) to.insert(to.end(), face.corners.begin(), face.corners.end());
    };
    for (const bool shell : {false, true}) {
        std::vector<Placed> placed(model.corners.size());
        for (std::size_t i = 0; i < placed.size(); ++i) {
            placed[i] = place(f, art, model, model.corners[i], ticks, shell);
            placed[i].position += base;
        }
        std::vector<Face> faces;
        // Triangles turned toward the eye; the shell only shows its near side.
        const auto triangle = [&](std::array<Placed, 3> p, std::array<SceneVertex, 3> v, std::vector<SceneVertex>* plain) {
            const auto middle = (p[0].position + p[1].position + p[2].position) / 3.0;
            const auto flat = glm::cross(p[1].position - p[0].position, p[2].position - p[0].position);
            if (shell && glm::dot(p[0].normal + p[1].normal + p[2].normal, middle) > 0) return;
            if (glm::dot(flat, middle) > 0) std::swap(v[1], v[2]);
            if (plain) plain->insert(plain->end(), v.begin(), v.end());
            else faces.push_back({v, glm::dot(middle, middle)});
        };
        const auto lightOn = [&](glm::dvec3 n) { return std::max(0.0, glm::dot(glm::normalize(n), sun.toSun)); };
        const auto plainVertex = [&](Placed const& p, glm::dvec2 uv, bool solid) {
            const double facing = std::abs(glm::dot(glm::normalize(p.normal), glm::normalize(p.position)));
            auto color = shade(f, art, sun, uv, p.h, lightOn(p.normal), facing, ticks / 20, shell);
            if (solid) color.a = 1;
            else if (!shell) color.a *= (1 - smoothstep(solidTo, 1, p.h)) * f.life.fade;
            return SceneVertex{glm::vec3(p.position), glm::vec2(0.5f), glm::vec4(glm::clamp(color, 0.0, 1.0))};
        };
        for (const auto& quad : model.quads) {
            std::array<Placed, 4> p;
            std::array<glm::dvec2, 4> uv;
            double low = 1, high = 0;
            for (std::size_t k = 0; k < 4; ++k) {
                p[k] = placed[std::size_t(quad[k])], uv[k] = model.corners[std::size_t(quad[k])].uv;
                low = std::min(low, p[k].h), high = std::max(high, p[k].h);
            }
            const bool solid = !shell && present && low >= solidFrom && high <= solidTo;
            if (slot < 0 || solid) {
                const int split = slot < 0 ? 4 : 1;
                const auto point = [&](int i, int j) {
                    const double s = double(i) / split, t = double(j) / split;
                    const auto blend = [&](auto const& a, auto const& b, auto const& c, auto const& d) { return (a * (1 - s) + b * s) * (1 - t) + (d * (1 - s) + c * s) * t; };
                    const Placed at{blend(p[0].position, p[1].position, p[2].position, p[3].position), blend(p[0].normal, p[1].normal, p[2].normal, p[3].normal),
                                    blend(p[0].h, p[1].h, p[2].h, p[3].h)};
                    return std::pair(at, plainVertex(at, blend(uv[0], uv[1], uv[2], uv[3]), solid));
                };
                auto* plain = solid ? &out.solid : nullptr;
                for (int j = 0; j < split; ++j)
                    for (int i = 0; i < split; ++i) {
                        const auto a = point(i, j), b = point(i + 1, j), c = point(i + 1, j + 1), d = point(i, j + 1);
                        triangle({a.first, b.first, c.first}, {a.second, b.second, c.second}, plain);
                        triangle({a.first, c.first, d.first}, {a.second, c.second, d.second}, plain);
                    }
            }
            if (slot < 0) continue;
            // For the shader: height, time and light in the colour; the funnel's row in v.
            std::array<SceneVertex, 4> v;
            for (std::size_t k = 0; k < 4; ++k) {
                // A hair nearer than the solid body, which would otherwise tie with it.
                const auto at = p[k].position * (shell ? 1.0 : 0.999);
                const double cell = (slot * 2 + (shell ? 1 : 0) + 0.25 + std::clamp(uv[k].y, 0.0, 1.0) * 0.5) / (maxSlots * 2);
                v[k] = {glm::vec3(at), glm::vec2(float(0.25 + uv[k].x * 0.5), float(cell)),
                        glm::vec4(float(p[k].h), colorByte(int(time >> 8)), colorByte(int(time & 255)), float(lightOn(p[k].normal)))};
            }
            triangle({p[0], p[1], p[2]}, {v[0], v[1], v[2]}, nullptr);
            triangle({p[0], p[2], p[3]}, {v[0], v[2], v[3]}, nullptr);
        }
        sorted(faces, shell ? out.shell : out.core);
    }
}

std::vector<float> shaderNumbers(FunnelDraw const& f, Daylight const& sun) {
    const auto rounded = [](double value, double steps) { return float(std::round(value * steps) / steps); };
    const auto flash = flashColor(f);
    return {f.phase, float(dustOf(f)), rounded(touchOf(f), 24), rounded(f.strike, 12), f.flash, float(flash.x), float(flash.y), float(flash.z),
            f.tint.x, f.tint.y, f.tint.z, rounded(sun.sky.x, 100), rounded(sun.sky.y, 100), rounded(sun.sky.z, 100),
            rounded(f.ground.x, 60), rounded(f.ground.y, 60), rounded(f.ground.z, 60), rounded(daylightOf(sun), 60), rounded(f.life.fade, 24)};
}

ShaderTexture shaderTexture(Art const& art, std::vector<std::vector<float>> const& funnels) {
    ShaderTexture out(noiseSize * 2, noiseSize);
    for (int y = 0; y < noiseSize; ++y)
        for (int x = 0; x < noiseSize; ++x) {
            const auto value = art.noise[std::size_t(y) * noiseSize + std::size_t(x)];
            out.put(x, y, value, value, value);
        }
    for (std::size_t row = 0; row < funnels.size() && row < std::size_t(maxSlots); ++row) out.describe("CHSTRM", funnels[row], int(row));
    return out;
}

void buildDebris(FunnelDraw const& f, glm::dvec3 eye, double ticks, double brightness, std::map<std::string, std::vector<SceneVertex>>& out) {
    const auto& type = storm::type(f.kind);
    const double amount = smooth((f.life.reach - 0.7) / 0.3) * f.life.fade, distance = glm::distance(f.base, eye);
    if (amount < 0.02 || distance > 260 || f.palette.empty()) return;
    (void)ticks;
    const double span = std::min(type.height * 0.55, 90.0);
    const double detail = 1 - smooth((distance - 70) / 170) * 0.7;
    const int shown = std::min(type.debris, std::max(3, int(std::lround(type.debris * detail))));
    const double unitSize = (0.6 + type.width * 0.045) * (1 + (1 - detail) * 0.6);
    for (int i = 0; i < shown; ++i) {
        const auto roll = [&](int salt) { return double(unit(f.seed, i, salt)); };
        // StormVisual.Piece
        const double size0 = 0.8 + roll(31) * roll(32) * 2.2, orbit = 0.9 + roll(33) * 0.6, phase = roll(34), spin = 0.6 + roll(35) * 0.4,
                     rise = (0.0025 + roll(36) * 0.0035) / (0.7 + size0 * 0.3), tumbleX = (1.2 + roll(37) * 3) / (0.6 + size0 * 0.4),
                     tumbleY = (1.2 + roll(38) * 3) / (0.6 + size0 * 0.4), start = roll(39), turns = 0.3 + roll(40) * 0.6, wobblePhase = roll(41) * tau;
        const double raw = phase + f.age * rise, cycle = fract(raw);
        const double size = std::min(size0 * unitSize, 6.0) * amount * smooth(std::min(cycle * 6, (1 - cycle) * 6));
        if (size < 0.15) continue;
        const int lap = int(std::floor(raw));
        // Each lap shows another block, the common ones more often.
        double target = unit(f.seed * 64 + i, lap, 42), total = 0;
        for (const auto& [name, weight] : f.palette) total += weight;
        target *= total;
        auto const* block = &f.palette.back().first;
        for (const auto& [name, weight] : f.palette)
            if ((target -= weight) < 0) {
                block = &name;
                break;
            }
        const double climb = cycle * span / type.height, held = (1 - f.life.reach) + f.life.reach * climb;
        const double bend = std::pow(held, leanBend) * type.height;
        const double draw = 1 + (1 - smooth(cycle / 0.2)) * 0.6, fling = 1 + smooth((cycle - 0.7) / 0.3);
        const double wobble = 1 + std::sin(f.age * 0.04 + wobblePhase) * 0.18;
        const double r = radius(type, float(climb), f.life.reach, f.life.thin) * orbit * draw * fling * wobble;
        const double angle = start * tau + f.age * spin * type.spin * 0.02 + raw * turns * tau;
        const double bob = std::sin(f.age * 0.06 + wobblePhase) * 1.5;
        const glm::dvec3 center = f.base - eye + glm::dvec3(std::cos(angle) * r + f.lean.x * bend, 1 + cycle * span + bob, std::sin(angle) * r + f.lean.y * bend);
        const double ax = glm::radians(f.age * tumbleX), ay = glm::radians(f.age * tumbleY);
        const auto turn = [&](glm::dvec3 p) {
            p = {p.x * std::cos(ay) + p.z * std::sin(ay), p.y, -p.x * std::sin(ay) + p.z * std::cos(ay)};
            return glm::dvec3(p.x, p.y * std::cos(ax) - p.z * std::sin(ax), p.y * std::sin(ax) + p.z * std::cos(ax));
        };
        static const std::array<std::array<glm::dvec3, 3>, 6> sides{{
            {glm::dvec3(1, 0, 0), glm::dvec3(0, 1, 0), glm::dvec3(0, 0, 1)},
            {glm::dvec3(-1, 0, 0), glm::dvec3(0, 1, 0), glm::dvec3(0, 0, -1)},
            {glm::dvec3(0, 1, 0), glm::dvec3(0, 0, 1), glm::dvec3(1, 0, 0)},
            {glm::dvec3(0, -1, 0), glm::dvec3(0, 0, -1), glm::dvec3(1, 0, 0)},
            {glm::dvec3(0, 0, 1), glm::dvec3(1, 0, 0), glm::dvec3(0, 1, 0)},
            {glm::dvec3(0, 0, -1), glm::dvec3(-1, 0, 0), glm::dvec3(0, 1, 0)},
        }};
        auto& mesh = out[*block];
        for (const auto& [n, u, v] : sides) {
            // Minecraft's fixed light for block sides.
            const double side = n.y > 0 ? 1 : n.y < 0 ? 0.5 : n.z != 0 ? 0.8 : 0.6;
            const glm::vec4 color(glm::vec3(float(side * brightness)), 1);
            std::array<SceneVertex, 4> q;
            const std::array<glm::dvec2, 4> at{glm::dvec2(-1, -1), glm::dvec2(1, -1), glm::dvec2(1, 1), glm::dvec2(-1, 1)};
            for (std::size_t k = 0; k < 4; ++k)
                q[k] = {glm::vec3(center + turn((n + u * at[k].x + v * at[k].y) * (size / 2))), glm::vec2(float(at[k].x * 0.5 + 0.5), float(0.5 - at[k].y * 0.5)), color};
            for (const std::size_t k : {0, 1, 2, 0, 2, 3}) mesh.push_back(q[k]);
        }
    }
}

void SkyMood::step(std::vector<FunnelDraw> const& funnels, glm::dvec3 eye, double sunHeight, double elapsedTicks) {
    double clear = 1, total = 0;
    glm::dvec3 mixed(0);
    for (const auto& f : funnels) {
        const glm::dvec3 tint(f.tint);
        const double peak = std::max({1.0, tint.x, tint.y, tint.z});
        const double presence = smooth((f.life.reach - 0.15) / 0.6) * f.life.fade;
        const double closeness = 1 - smooth(glm::length(glm::dvec2(f.base.x - eye.x, f.base.z - eye.z)) / 380);
        const double weight = presence * closeness * std::clamp(double(type(f.kind).width / type(Kind::Tornado).width), 0.45, 1.0);
        if (weight <= 0) continue;
        clear *= 1 - weight * 0.95;
        mixed += tint / peak * weight;
        total += weight;
    }
    const double target = total > 0 ? 1 - clear : 0, dt = std::clamp(elapsedTicks, 0.0, 40.0);
    const double rate = 1 - std::exp(-dt / (target > blend ? 25.0 : 120.0));
    const bool wasClear = blend <= 0;
    blend += (target - blend) * rate;
    if (target <= 0 && blend < 0.02) {
        *this = {};
        return;
    }
    if (total > 0) {
        const auto goal = mixed / total * (0.09 * glm::mix(0.35, 1.0, smooth((sunHeight + 0.25) / 0.55)));
        color = wasClear ? goal : glm::mix(color, goal, rate);
    }
    display = glm::pow(color * 0.78, glm::dvec3(1 / 2.2));
}

glm::dvec3 SkyMood::tint(glm::dvec3 sky) const { return blend <= 0 ? sky : glm::mix(sky, display, blend * 0.95); }
}
