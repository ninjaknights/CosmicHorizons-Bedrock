#include "weather/Aurora.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace cosmos::aurora {
namespace {
constexpr double tau = 6.283185307179586;

// AuroraRenderer constants.
constexpr double maxAltitude = 600, altitudePerFar = 0.28, pillarSpacing = 32;
constexpr int minPillars = 48, maxPillars = 140;
constexpr double headingA = 0.6, headingB = 1.8;
// aurora.vsh / aurora.fsh constants.
constexpr double cellWidth = 6, density = 0.03;
// Pillar boxes overlap 1.7 times along the curtain with soft ends: about 1.5 boxes light a point.
constexpr double coverage = 4.5; // Their thickness shows too, edge on; measured against the shader.
// Pillars in the shader's texture.
constexpr int pillarColumns = 16, pillarRows = 128;
// Ribbon sampling: columns per pillar, and rows down to the lower hem (then one past it, dark).
constexpr double columnsPerPillar = 1.5;
constexpr int rows = 7;

double clamp01(double x) { return std::clamp(x, 0.0, 1.0); }
double smoothstep(double edge0, double edge1, double x) {
    const double t = clamp01((x - edge0) / (edge1 - edge0));
    return t * t * (3 - 2 * t);
}
double fract(double x) { return x - std::floor(x); }

// AuroraRenderer.hash: Java int arithmetic, so the curtains match Cosmic Horizons'.
double hash(int seed) {
    auto s = std::uint32_t(seed);
    s = (s << 13) ^ s;
    s = s * (s * s * 15731u + 789221u) + 1376312589u;
    return float(std::int32_t(s & 0x7fffffffu)) / float(0x7fffffff);
}

double drift(double seconds) { return seconds + 8.0 * std::sin(seconds * 0.04); }
double phase(double seconds, double speed) { return std::fmod(seconds * speed, tau); }

// aurora.vsh cellHash / cellBlink.
double cellHash(double cell, double salt) { return fract(std::sin(cell * 12.9898 + salt) * 43758.5453); }
double cellBlink(double cell, double salt, double cellPhase) {
    const double rate = 1 + std::floor(cellHash(cell, salt) * 3);
    const double shift = cellHash(cell + 17, salt) * tau;
    return 1 - 0.8 * smoothstep(0.6, 0.97, std::sin(cellPhase * rate + shift));
}

// AuroraRenderer.Curtain: fixed rolls per curtain.
struct Curtain {
    double cos, sin, offset, center, span, bend, amp, freq, speed, height, lift, seed, tilt, roll;
    explicit Curtain(int id) {
        const int base = id * 16;
        const double heading0 = hash(base), offset0 = hash(base + 1), center0 = hash(base + 2), span0 = hash(base + 3), bend0 = hash(base + 4),
                     amp0 = hash(base + 5), freq0 = hash(base + 6), speed0 = hash(base + 7), height0 = hash(base + 8), lift0 = hash(base + 9);
        const bool lead = id < 2;
        const double heading = id == 0 ? headingA : id == 1 ? headingB : headingA + (heading0 - 0.5) * 1.8;
        cos = std::cos(heading);
        sin = std::sin(heading);
        offset = (offset0 - 0.5) * (lead ? 0.3 : 1.5);
        center = (center0 - 0.5) * (lead ? 0.2 : 0.6);
        span = lead ? 0.75 + 0.15 * span0 : 0.4 + 0.5 * span0;
        bend = (bend0 - 0.5) * 0.6;
        amp = 0.6 + 0.5 * amp0;
        freq = 0.7 + 0.4 * freq0;
        speed = 1 + std::floor(speed0 * 1.99);
        height = 0.6 + 0.7 * height0;
        lift = (lift0 - 0.5) * 0.5;
        seed = float(heading0 * tau);
        tilt = span0;
        roll = lift0;
    }
};

std::array<Curtain, curtainCount> const& curtains() {
    static const auto all = [] {
        return std::array<Curtain, curtainCount>{Curtain(0), Curtain(1), Curtain(2), Curtain(3), Curtain(4), Curtain(5), Curtain(6), Curtain(7)};
    }();
    return all;
}

// One ribbon column: a pillar's box centre plane at a point along the curtain.
struct Column {
    glm::dvec3 center; // Camera-relative.
    glm::dvec3 normal; // Across the curtain.
    double height, brightness, tip, extra, along;
};

glm::dvec3 ramp(AuroraWeather const& c, double t) {
    if (t < 0.4) return glm::mix(c.top, c.upper, t / 0.4);
    if (t < 0.7) return glm::mix(c.upper, c.mid, (t - 0.4) / 0.3);
    return glm::mix(c.mid, c.bottom, (t - 0.7) / 0.3);
}

void emit(std::vector<SceneVertex>& out, SceneVertex a, SceneVertex b, SceneVertex c) {
    const auto n = glm::cross(glm::dvec3(b.position - a.position), glm::dvec3(c.position - a.position));
    if (glm::dot(n, -glm::dvec3(a.position)) < 0) std::swap(b, c);
    out.push_back(a), out.push_back(b), out.push_back(c);
}
}

bool auroraDay(std::int64_t dayTime) {
    const std::int64_t day = dayTime >= 0 ? dayTime / 24000 : -((-dayTime + 23999) / 24000);
    return ((day % 3) + 3) % 3 == 0;
}

double visibility(double timeOfDay) {
    // Level.getStarBrightness: 1 - (cos(angle * 2 pi) * 2 + 0.25), clamped, halved; then doubled.
    return clamp01(1 - (std::cos(timeOfDay * tau) * 2 + 0.25));
}

double Fade::step(double target, double seconds) {
    constexpr double fadeSeconds = 1.5, maxStep = 0.1, cutoff = 0.002;
    seconds = std::clamp(seconds, 0.0, maxStep);
    blend += (target - blend) * (1 - std::exp(-seconds / fadeSeconds));
    if (target == 0 && blend < cutoff) blend = 0;
    const double t = clamp01(blend);
    return t * t * (3 - 2 * t);
}

std::vector<std::uint8_t> rayTexture() {
    // streakWave's three waves, rounded to whole cycles a tile so it tiles, as streakMul.
    std::vector<std::uint8_t> pixels(std::size_t(textureWidth) * textureHeight * 4);
    const int tile = textureWidth / 2;
    for (int x = 0; x < textureWidth; ++x) {
        const double a = tau * ((x % tile) + 0.5) / tile;
        const double streak = clamp01(0.5 + 0.28 * std::sin(a * 4) + 0.2 * std::sin(a * 7 + 1.3) + 0.12 * std::sin(a * 16 + 2.1));
        const auto value = std::uint8_t(std::lround(255 * (0.35 + 0.65 * streak * streak)));
        for (int y = 0; y < textureHeight; ++y) {
            auto* p = &pixels[(std::size_t(y) * textureWidth + std::size_t(x)) * 4];
            p[0] = p[1] = p[2] = value;
            p[3] = 255;
        }
    }
    return pixels;
}

bool inBiomes(std::vector<std::string> const& biomes, std::string const& biome, std::vector<std::string> const& tags) {
    if (biomes.empty()) return true;
    for (const auto& entry : biomes) {
        if (!entry.empty() && entry[0] == '#') {
            if (std::find(tags.begin(), tags.end(), entry.substr(1)) != tags.end()) return true;
        } else if (entry == biome) {
            return true;
        }
    }
    return false;
}

Field field(double seconds) {
    const double altitude = std::min(maxAltitude, fadeEnd * altitudePerFar);
    const double reach = std::sqrt(std::max(fadeEnd * fadeEnd - altitude * altitude, 40000.0));
    const int pillars = std::clamp(int(std::ceil(reach * 2 / pillarSpacing)), minPillars, maxPillars);
    const double waveK = tau / reach, sizeX = altitude * 0.6;
    const double s = drift(seconds);
    Field out{{}, {phase(s, 0.070), phase(s, 0.100)}, sizeX, altitude * 0.06};
    for (const auto& c : curtains()) {
        // Curtain.prepare.
        const double span = c.span * reach, tall = c.height * sizeX, curtainK = waveK * c.freq, slopeGain = c.amp * c.freq * tau, bias = c.seed * 37;
        const double pulse = phase(s, 0.040), activity = 0.65 + 0.35 * std::sin(pulse + c.roll * tau);
        const glm::dvec2 direction(c.cos, c.sin), across(-c.sin, c.cos);
        // aurora.vsh.
        for (int i = 0; i < pillars; ++i) {
            const double cell = (i + 0.5) / cellWidth, u = (i + 0.5) / pillars * 2 - 1, at = c.center * reach + u * span, part = u * span / reach;
            const double edge = 1 - smoothstep(0.45, 1, std::abs(u));
            const double wave = 0.75 + 0.25 * std::sin(at * waveK * 1.9 + pulse * c.speed + c.seed * 2);
            const double blink = glm::mix(cellBlink(std::floor(cell), bias, phase(s, 0.090)), cellBlink(std::floor(cell) + 1, bias, phase(s, 0.090)), smoothstep(0, 1, fract(cell)));
            const double brightness = wave * edge * activity * blink;
            if (brightness < 0.004) continue;
            const double sway1 = at * curtainK * 0.8 + phase(s, 0.010) * c.speed + c.seed, sway2 = at * curtainK * 1.7 + phase(s, 0.014) * c.speed + c.seed * 1.7,
                         sway3 = at * curtainK * 3.3 + phase(s, 0.018) * c.speed + c.seed * 2.3;
            const double sway = (c.bend * part * part + c.amp * (std::sin(sway1) * 0.14 + std::sin(sway2) * 0.045 + std::sin(sway3) * 0.012)) * reach;
            const double slope = 2 * c.bend * part + slopeGain * (std::cos(sway1) * 0.112 + std::cos(sway2) * 0.0765 + std::cos(sway3) * 0.0396);
            const double rise = (std::sin(at * curtainK * 1.3 + phase(s, 0.028) * c.speed + c.seed * 1.5) * 0.20 +
                                 std::sin(at * curtainK * 2.9 - phase(s, 0.044) * c.speed + c.seed * 2.5) * 0.08) * sizeX;
            const glm::dvec2 xz = direction * at + across * (c.offset * reach + sway);
            const glm::dvec3 middle(xz.x, altitude + c.lift * sizeX + rise, xz.y);
            const double spacing = 2 * span / pillars, slopeNorm = 1 / std::sqrt(1 + slope * slope);
            if (glm::length(middle) > fadeEnd + tall + spacing * 2) continue;
            const double tip = 0.78 + 0.22 * std::sin(at * waveK * 2.6 + phase(s, 0.020) + c.seed * 3) + 0.1 * std::sin(at * waveK * 5.3 - phase(s, 0.028) + c.seed);
            out.pillars.push_back({middle, glm::normalize(direction + across * slope), std::clamp(tip, 0.55, 1.0), brightness, 0.5 * 1.7 * spacing / slopeNorm,
                                   tall * (0.5 + 0.5 * edge), (c.tilt - 0.5) * 0.3 + 0.08 * std::sin(at * waveK * 1.4 + pulse + c.seed), at + bias, slopeNorm});
        }
    }
    if (out.pillars.size() > std::size_t(pillarColumns * pillarRows)) out.pillars.resize(pillarColumns * pillarRows);
    return out;
}

void buildPillars(Field const& field, double scale, std::vector<SceneVertex>& out) {
    for (std::size_t i = 0; i < field.pillars.size(); ++i) {
        const auto& p = field.pillars[i];
        const glm::dvec3 axes[] = {glm::dvec3(p.along.x, 0, p.along.y) * p.halfLength, {0, p.tall / 2, 0}, glm::dvec3(-p.along.y, 0, p.along.x) * (field.thickness / 2)};
        // Three quarters of the texture are pillars.
        const glm::vec2 uv(float((i % pillarColumns + 0.5) / pillarColumns * 0.75), float((double(i / pillarColumns) + 0.5) / pillarRows));
        for (int axis = 0; axis < 3; ++axis) {
            const double side = glm::dot(p.middle, axes[axis]) > 0 ? 1 : -1;
            const auto &right = axes[(axis + 1) % 3], &up = axes[(axis + 2) % 3];
            for (const double way : {side, -side}) {
                const auto face = p.middle + axes[axis] * way;
                if (glm::dot(face, axes[axis] * way) <= 0) continue; // A near side.
                const auto corner = [&](double r, double u) { return SceneVertex{glm::vec3((face + right * r + up * u) * scale), uv, glm::vec4(1)}; };
                const auto a = corner(-1, -1), b = corner(1, -1), c = corner(1, 1), d = corner(-1, 1);
                emit(out, a, b, c);
                emit(out, a, c, d);
            }
        }
    }
}

ShaderTexture shaderTexture(AuroraWeather const& colors, Field const& field, double blend, glm::dvec3 camera) {
    ShaderTexture out(pillarColumns * 24 * 4 / 3, pillarRows);
    const auto put = [&](int x, int y, double value) {
        const auto bits = std::bit_cast<std::uint32_t>(float(value));
        out.put(x, y, std::uint8_t(bits >> 24), std::uint8_t(bits >> 16), std::uint8_t(bits >> 8));
        out.put(x + 1, y, std::uint8_t(bits), 0, 0);
    };
    for (std::size_t i = 0; i < field.pillars.size(); ++i) {
        const auto& p = field.pillars[i];
        const double numbers[] = {p.middle.x, p.middle.y, p.middle.z, p.along.x, p.along.y, p.tip, p.brightness, p.halfLength, p.tall, p.extra, p.start, p.slope};
        for (int n = 0; n < 12; ++n) put(int(i % pillarColumns) * 24 + n * 2, int(i / pillarColumns), numbers[n]);
    }
    std::vector<float> all;
    for (const auto& color : {colors.top, colors.upper, colors.mid, colors.bottom})
        for (int k = 0; k < 3; ++k) all.push_back(float(color[k]));
    for (const double v : {colors.gradient, blend, field.sizeX, field.thickness, fadeEnd, field.phase.x, field.phase.y, camera.x, camera.y, camera.z}) all.push_back(float(v));
    out.describe("CHAURO", all);
    return out;
}

void build(AuroraWeather const& colors, double seconds, double blend, double scale, std::vector<SceneVertex>& out) {
    if (blend <= 0) return;
    // AuroraRenderer.render: the sky the curtains fill.
    const double altitude = std::min(maxAltitude, fadeEnd * altitudePerFar);
    const double reach = std::sqrt(std::max(fadeEnd * fadeEnd - altitude * altitude, 40000.0));
    const int pillars = std::clamp(int(std::ceil(reach * 2 / pillarSpacing)), minPillars, maxPillars);
    const double waveK = tau / reach, sizeX = altitude * 0.6, thickness = altitude * 0.06;

    const double s = drift(seconds);
    const glm::dvec3 wave(phase(s, 0.010), phase(s, 0.014), phase(s, 0.018));
    const glm::dvec2 tip(phase(s, 0.020), phase(s, 0.028)), lift(phase(s, 0.028), phase(s, 0.044));
    const double pulse = phase(s, 0.040);
    const glm::dvec2 ray(phase(s, 0.070), phase(s, 0.100));
    const double cellPhase = phase(s, 0.090);

    const int columns = int(std::ceil(pillars * columnsPerPillar));
    std::vector<Column> line(std::size_t(columns) + 1);
    // The rays drift with the shader's slowest streak wave.
    const double rayShift = ray.x / 0.105;
    for (const auto& c : curtains()) {
        // Curtain.prepare.
        const double centerBlocks = c.center * reach, spanBlocks = c.span * reach, offsetBlocks = c.offset * reach;
        const double heightBlocks = c.height * sizeX, liftBlocks = c.lift * sizeX;
        const double curtainK = waveK * c.freq, slopeGain = c.amp * c.freq * tau, alongBias = c.seed * 37;
        const double extraBase = (c.tilt - 0.5) * 0.3;
        const double activity = 0.65 + 0.35 * std::sin(pulse + c.roll * tau);
        const glm::dvec3 a(wave.x * c.speed + c.seed, wave.y * c.speed + c.seed * 1.7, wave.z * c.speed + c.seed * 2.3);
        const glm::dvec3 b(lift.x * c.speed + c.seed * 1.5, -lift.y * c.speed + c.seed * 2.5, pulse * c.speed + c.seed * 2);
        const glm::dvec3 t(tip.x + c.seed * 3, -tip.y + c.seed, pulse + c.seed);
        const glm::dvec2 direction(c.cos, c.sin), across(-c.sin, c.cos);

        // aurora.vsh, per point along the curtain.
        for (int j = 0; j <= columns; ++j) {
            const double u = -1 + 2.0 * j / columns;
            const double alongPos = centerBlocks + u * spanBlocks;
            const double reachFrac = u * spanBlocks / reach;
            const double sway1 = alongPos * curtainK * 0.8 + a.x, sway2 = alongPos * curtainK * 1.7 + a.y, sway3 = alongPos * curtainK * 3.3 + a.z;
            const double sway = (c.bend * reachFrac * reachFrac + c.amp * (std::sin(sway1) * 0.14 + std::sin(sway2) * 0.045 + std::sin(sway3) * 0.012)) * reach;
            const double slope = 2 * c.bend * reachFrac + slopeGain * (std::cos(sway1) * 0.112 + std::cos(sway2) * 0.0765 + std::cos(sway3) * 0.0396);
            const double rise = (std::sin(alongPos * curtainK * 1.3 + b.x) * 0.20 + std::sin(alongPos * curtainK * 2.9 + b.y) * 0.08) * sizeX;
            const glm::dvec2 xz = direction * alongPos + across * (offsetBlocks + sway);
            const double edgeEnv = 1 - smoothstep(0.45, 1.0, std::abs(u));
            const double waveMul = 0.75 + 0.25 * std::sin(alongPos * waveK * 1.9 + b.z);
            const double cellPos = (u + 1) * 0.5 * pillars / cellWidth;
            const double cellBase = std::floor(cellPos);
            const double blink = glm::mix(cellBlink(cellBase, alongBias, cellPhase), cellBlink(cellBase + 1, alongBias, cellPhase),
                                          smoothstep(0.0, 1.0, fract(cellPos)));
            const glm::dvec2 tangent = glm::normalize(direction + across * slope);
            auto& column = line[std::size_t(j)];
            column.center = {xz.x, altitude + liftBlocks + rise, xz.y};
            column.normal = {-tangent.y, 0, tangent.x};
            column.height = heightBlocks * (0.5 + 0.5 * edgeEnv);
            column.brightness = waveMul * edgeEnv * activity * blink;
            column.tip = std::clamp(0.78 + 0.22 * std::sin(alongPos * waveK * 2.6 + t.x) + 0.1 * std::sin(alongPos * waveK * 5.3 + t.y), 0.55, 1.0);
            column.extra = extraBase + 0.08 * std::sin(alongPos * waveK * 1.4 + t.z);
            column.along = alongPos + alongBias;
        }

        // aurora.fsh, down each column: rows packed towards the glowing lower hem.
        // aurora.fsh streakWave lifts the hem in step with the rays. The ribbon samples it once a
        // column, so only its slow wave moves the hem (box-filtered over a column's width): the
        // faster ones would alias into a sawtooth. They light the rays through the texture.
        const double width = 2 * spanBlocks / columns;
        const double slowWave = 0.28 * std::max(std::sin(0.105 * width * 0.5) / (0.105 * width * 0.5), 0.0);
        const auto vertex = [&](Column const& column, int row, double& lit) {
            const double streak = 0.5 + slowWave * std::sin(column.along * 0.105 + ray.x);
            const double rayTip = std::clamp(column.tip + 0.22 * (streak - 0.5), 0.35, 1.0);
            const double k = double(row) / (rows - 1);
            const double fromTop = row < rows ? rayTip * (1 - (1 - k) * (1 - k)) : rayTip + 1.0 / 12;
            const glm::dvec3 position = column.center + glm::dvec3(0, (0.5 - fromTop) * column.height, 0);
            const double distance = glm::length(position);
            const double far = 1 - smoothstep(fadeEnd * 0.35, fadeEnd, distance);
            const double fade = far * far * smoothstep(sizeX * 0.15, sizeX * 0.45, distance);
            const double facing = std::abs(glm::dot(position / std::max(distance, 1e-6), column.normal));
            const double path = std::min(thickness / std::max(facing, 0.1), 3 * thickness);
            const double below = std::max(rayTip - fromTop, 0.0);
            const double hem = 1 + 1.5 * std::exp(-below * 14);
            const double tipFade = row < rows ? 1 : 0;
            const double wobble = 0.88 + 0.12 * std::sin(fromTop * 10 + ray.x * 3);
            const double heightFade = glm::mix(fromTop * fromTop * fromTop, 1.0, colors.gradient);
            const double d = heightFade * tipFade * hem * wobble * path * density;
            const double alpha = std::min(coverage * d / (1 + d), 1.0);
            const auto color = ramp(colors, clamp01(fromTop + column.extra)) * (1.2 / 1.3 * alpha * fade * blend * column.brightness);
            lit = std::max({lit, color.r, color.g, color.b});
            return SceneVertex{glm::vec3(position * scale), glm::vec2(0, 0.5f), glm::vec4(glm::vec3(color), 1.0f)};
        };
        std::array<SceneVertex, rows + 1> left{}, right{};
        std::array<double, rows + 1> leftLit{}, rightLit{};
        for (int j = 0; j <= columns; ++j) {
            for (int r = 0; r <= rows; ++r) {
                rightLit[std::size_t(r)] = 0;
                right[std::size_t(r)] = vertex(line[std::size_t(j)], r, rightLit[std::size_t(r)]);
            }
            if (j > 0) {
                const float u0 = float(fract((line[std::size_t(j - 1)].along + rayShift) / rayPeriod) * 0.5);
                const float u1 = u0 + float((line[std::size_t(j)].along - line[std::size_t(j - 1)].along) / rayPeriod * 0.5);
                for (int r = 0; r < rows; ++r) {
                    const auto i = std::size_t(r);
                    if (std::max({leftLit[i], leftLit[i + 1], rightLit[i], rightLit[i + 1]}) < 1e-4) continue;
                    auto l0 = left[i], l1 = left[i + 1], r0 = right[i], r1 = right[i + 1];
                    l0.uv.x = l1.uv.x = u0;
                    r0.uv.x = r1.uv.x = u1;
                    emit(out, l0, r0, r1);
                    emit(out, l0, r1, l1);
                }
            }
            left = right;
            leftLit = rightLit;
        }
    }
}
}
