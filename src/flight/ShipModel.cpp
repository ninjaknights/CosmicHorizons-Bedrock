#include "flight/ShipModel.h"

#include <glm/geometric.hpp>
#include <glm/matrix.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <numbers>

namespace cosmos::flight {
namespace {
double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }
double smooth(double t) { return t * t * (3 - 2 * t); }
double ease(double t) { return smooth(clamp01(t)); }

// ShipAnimation
enum Clip { cabinClip, landingClip, cabinLandedClip, reversalClip, leftUpDown, leftLeftRight, rightLeftRight, rightUpDown, rightBrake, clips };
constexpr double stickStart = 0.25, stickHalf = 0.4375, stickTop = 0.625, sideCentre = 0.5, sideTime = 0.25, sideReach = 0.6;
constexpr double backReach = 0.8, forwardReach = 0.8, brakeEnd = 1.25, brakeRaise = 0.35;

bool still(glm::mat4 const& m) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 3; ++r)
            if (std::abs(m[c][r] - (c == r ? 1.0f : 0.0f)) > 1e-4f) return false;
    return true;
}
}

std::optional<Model> loadModel(std::filesystem::path const& file) {
    std::ifstream in(file, std::ios::binary);
    const auto json = nlohmann::json::parse(in, nullptr, false);
    if (!json.is_object() || !json.contains("parts") || !json.contains("animations")) return std::nullopt;
    Model model;
    try {
        for (const auto& part : json["parts"]) {
            auto& made = model.parts.emplace_back();
            made.name = part.at("name").get<std::string>();
            if (made.name == "Rear") model.pod = int(model.parts.size()) - 1;
            for (const auto& c : part.at("corners")) {
                const auto v = c.get<std::array<float, 8>>();
                made.corners.push_back({{v[0], v[1], v[2]}, {v[3], v[4]}, {v[5], v[6], v[7]}});
            }
            if (made.corners.size() % 3) return std::nullopt;
        }
        for (const auto& animation : json["animations"]) {
            auto& made = model.animations.emplace_back();
            made.duration = animation.at("duration").get<double>();
            for (const auto& [part, values] : animation.at("parts").items()) {
                auto& track = made.tracks.emplace_back();
                track.part = std::stoi(part);
                const auto numbers = values.get<std::vector<float>>();
                for (std::size_t i = 0; i + 12 <= numbers.size(); i += 12) {
                    glm::mat4 m(1);
                    for (int n = 0; n < 12; ++n) m[n / 3][n % 3] = numbers[i + n];
                    track.frames.push_back(m);
                }
                if (track.frames.empty() || track.part < 0 || track.part >= int(model.parts.size())) return std::nullopt;
            }
        }
    } catch (nlohmann::json::exception const&) {
        return std::nullopt;
    }
    if (model.parts.empty() || model.animations.size() < clips) return std::nullopt;
    return model;
}

std::optional<glm::mat4> Model::at(int animation, int part, double seconds) const {
    const auto& clip = animations[animation];
    for (const auto& track : clip.tracks) {
        if (track.part != part) continue;
        const double frame = clamp01(seconds / clip.duration) * double(track.frames.size() - 1);
        const auto first = std::min(std::size_t(frame), track.frames.size() - 1), second = std::min(first + 1, track.frames.size() - 1);
        const float t = float(frame - double(first));
        const auto m = track.frames[first] * (1 - t) + track.frames[second] * t;
        return still(m) ? std::nullopt : std::optional(m);
    }
    return std::nullopt;
}

std::vector<glm::mat4> posedParts(Model const& model, Pose const& pose) {
    const auto length = [&](int clip) { return model.animations[clip].duration; };
    const double cabin = ease(pose.cabin), landing = ease(pose.landing), reversal = ease(pose.reversal);
    const int cabinNow = pose.landedCabin ? cabinLandedClip : cabinClip;
    const double brake = clamp01(pose.reversal), raise = ease(brake / brakeRaise);
    const double travel = stickStart + (stickHalf - stickStart) * clamp01(pose.stickThrottle) + (stickTop - stickHalf) * clamp01(pose.stickBoost);
    const double pitchReach = pose.pitch < 0 ? (stickHalf - stickStart) * backReach * pose.pitch : (stickTop - stickHalf) * forwardReach * pose.pitch;
    std::vector<glm::mat4> out(model.parts.size(), glm::mat4(1));
    for (int i = 0; i < int(out.size()); ++i) {
        if (const auto m = model.at(cabinNow, i, cabin * length(cabinNow))) out[i] = *m;
        else if (const auto gear = model.at(landingClip, i, landing * length(landingClip))) out[i] = *gear;
        else if (const auto flip = model.at(reversalClip, i, reversal * length(reversalClip))) out[i] = *flip;
        else {
            // The pilot's sticks: the left one steers, the right one is the throttle and the roll.
            auto first = model.at(leftUpDown, i, stickStart + ease(pose.seated) * (stickHalf - stickStart + pitchReach));
            auto second = model.at(leftLeftRight, i, sideCentre - sideTime * sideReach * pose.yaw);
            if (!first && !second) {
                first = brake > brakeRaise ? model.at(rightBrake, i, clamp01((brake - brakeRaise) / (1 - brakeRaise)) * brakeEnd)
                                           : model.at(rightUpDown, i, travel + (stickTop - travel) * raise);
                second = model.at(rightLeftRight, i, sideCentre - sideTime * sideReach * pose.roll);
            }
            if (first) out[i] = *first;
            if (second) out[i] = *second * out[i];
        }
    }
    return out;
}

// ---- Plumes ----------------------------------------------------------------------------------------
namespace {
// SteelShipLook's thrusters: on the model, in sixteenths of a unit, with the plume's size.
struct Thruster {
    Vec nozzle;
    double exhaust; // Along z.
    bool reverse;
};
constexpr std::array thrusters{Thruster{{-16.5, 8, 24}, 1, false}, Thruster{{16.5, 8, 24}, 1, false}, Thruster{{-16.5, 8, -24}, -1, true},
                               Thruster{{16.5, 8, -24}, -1, true}};
constexpr Vec plumeSize{0.98, 4.5, 1.525};
constexpr double linearBend = 0.45, spinBend = 15, maxBend = 1.3, multiplier = 1.4; // ION
constexpr glm::vec3 coreColor{.1f, .5f, 1}, shockColor{.3f, .7f, 1};

float fraction(float v) { return v - std::floor(v); }
float thrustHash(float seed) { return fraction(seed * (fraction(seed * 7.512f + 0.426f) + 2.327f) * 1.512f + 0.265f); }
float thrustHash(float x, float y) { return thrustHash(y + thrustHash(x) * 100); }
float valueNoise(glm::vec2 p) {
    const glm::vec2 cell = glm::floor(p), f = p - cell, w = f * f * (3.0f - 2.0f * f);
    const float a = thrustHash(cell.x, cell.y), b = thrustHash(cell.x + 1, cell.y), c = thrustHash(cell.x, cell.y + 1), d = thrustHash(cell.x + 1, cell.y + 1);
    return glm::mix(glm::mix(a, c, w.y), glm::mix(b, d, w.y), w.x);
}
float rounded(float x, float y) { // super8ellipsoidSDF
    x *= x, x *= x, x *= x, y *= y, y *= y, y *= y;
    return std::sqrt(std::sqrt(std::sqrt(x + y)));
}

// thrust.fsh in the plume's box: nozzle at y -0.5, the flame's tip at 0.5.
struct Plume {
    float power, first, turbulence;
    glm::vec2 bend, shrink;

    struct Hit {
        glm::vec4 light{0};
        float entry = 1e9f;
    };
    static std::optional<glm::vec2> box(glm::vec3 from, glm::vec3 to, glm::vec3 low, glm::vec3 high) {
        float enter = 0, exit = 1e9f;
        for (int i = 0; i < 3; ++i) {
            if (std::abs(to[i]) < 1e-9f) {
                if (from[i] < low[i] || from[i] > high[i]) return std::nullopt;
                continue;
            }
            const float a = (low[i] - from[i]) / to[i], b = (high[i] - from[i]) / to[i];
            enter = std::max(enter, std::min(a, b)), exit = std::min(exit, std::max(a, b));
        }
        return exit > enter ? std::optional(glm::vec2(enter, exit)) : std::nullopt;
    }
    void march(Hit& hit, glm::vec3 from, glm::vec3 to, float half, float top, int steps, int layer) const {
        const glm::vec3 low(-half * shrink.x, -0.5f, -half * shrink.y), high(half * shrink.x, top, half * shrink.y);
        const glm::vec3 reachLow(low.x + std::min(bend.x, 0.f), low.y, low.z + std::min(bend.y, 0.f));
        const glm::vec3 reachHigh(high.x + std::max(bend.x, 0.f), high.y, high.z + std::max(bend.y, 0.f));
        const float stretch = std::max((reachHigh.x - reachLow.x) / (high.x - low.x), (reachHigh.z - reachLow.z) / (high.z - low.z));
        steps = std::min(int(float(steps) * stretch), steps * 3);
        const auto range = box(from, to, reachLow, reachHigh);
        if (!range) return;
        hit.entry = std::min(hit.entry, range->x);
        const float step = (range->y - range->x) / float(steps);
        for (int i = 0; i <= steps; ++i) {
            const glm::vec3 p = from + to * (range->x + step * float(i));
            const float out = std::clamp(p.y + 0.5f, 0.f, 1.f);
            const float x = (p.x - bend.x * out * out - low.x) / (high.x - low.x) * 2 - 1, z = (p.z - bend.y * out * out - low.z) / (high.z - low.z) * 2 - 1;
            const float y = (p.y - low.y) / (high.y - low.y) * 2 - 1, radial = rounded(x, z);
            glm::vec4 sample;
            if (layer == 0) {
                const float biased = y * 0.49f + 0.51f;
                const float density = std::clamp((1 - std::sqrt(radial * radial + std::max(biased, 0.f))) / biased, 0.f, 1.f);
                sample = glm::vec4(coreColor * (1 - y * 0.9f), density) * 0.85f;
            } else {
                const float disk = y + 0.4f, pinched = disk + (1 - std::abs(disk)) * 0.5f;
                const float density = std::clamp(1 - std::sqrt(radial * radial + std::abs(pinched)), 0.f, 1.f);
                const float strength = layer == 1 ? 30 * power * float(multiplier) * 0.7f + 0.3f : 7.f;
                sample = glm::vec4(shockColor, 1) * (density * strength);
            }
            hit.light += sample * step;
        }
    }
    Hit trace(glm::vec3 from, glm::vec3 to) const {
        Hit hit;
        const float hashed = first + turbulence;
        march(hit, from, to, 0.3f, std::min(glm::mix(-0.25f, 0.5f - hashed * 0.1f, power * float(multiplier)), 0.5f), 10, 0);
        const float second = thrustHash(first * 100) + turbulence;
        march(hit, from, to, 0.07f, -0.28f + second * 0.03f, 4, 1);
        march(hit, from, to, 0.14f, -0.15f + second * 0.05f, 5, 2);
        hit.light *= float(smooth(clamp01(power / 0.12)));
        return hit;
    }
};

// The plume as the screen sees it: a grid over its outline, each corner traced through the flame.
void buildPlume(Vec nozzle, glm::dmat3 const& basis, Vec size, double power, double glow, Vec bend, Vec origin, Vec camera, double seconds,
                std::vector<SceneVertex>& out) {
    const double bendX = std::clamp(bend.x, -maxBend, maxBend), bendZ = std::clamp(bend.z, -maxBend, maxBend);
    const Vec shaped(size.x + 2 * std::abs(bendX), size.y, size.z + 2 * std::abs(bendZ));
    const Vec center = nozzle - basis[1] * (size.y / 2 + 0.001);
    const Vec away = center - camera;
    const double distance = glm::length(away);
    if (distance < 1e-3 || distance > 600) return;

    // Into the box: the y axis runs from the nozzle outwards.
    const auto inside = [&](Vec v) {
        const Vec local = glm::transpose(basis) * v;
        return glm::vec3(float(local.x / shaped.x), float(-local.y / shaped.y), float(local.z / shaped.z));
    };
    const auto from = inside(camera - center);
    const Vec ahead = away / distance;
    Vec along = basis[1] - ahead * glm::dot(basis[1], ahead);
    if (glm::dot(along, along) < 1e-6) along = glm::cross(ahead, std::abs(ahead.y) < 0.9 ? Vec(0, 1, 0) : Vec(1, 0, 0));
    along = glm::normalize(along);
    const Vec side = glm::cross(ahead, along);
    double left = 1e9, right = -1e9, bottom = 1e9, top = -1e9;
    bool close = false;
    for (int i = 0; i < 8; ++i) {
        const Vec corner = center + basis * (shaped * Vec(i & 1 ? .34 : -.34, i & 2 ? .5 : -.5, i & 4 ? .34 : -.34)) - camera;
        const double depth = glm::dot(corner, ahead);
        if (depth < 0.15) {
            close = true;
            break;
        }
        const double x = glm::dot(corner, side) / depth, y = glm::dot(corner, along) / depth;
        left = std::min(left, x), right = std::max(right, x), bottom = std::min(bottom, y), top = std::max(top, y);
    }
    if (close) left = bottom = -2.5, right = top = 2.5;

    const float clock = float(std::fmod(seconds, 1000.0));
    Plume plume{float(power), thrustHash(clock), 0, glm::vec2(bendX / shaped.x, bendZ / shaped.z), glm::vec2(size.x / shaped.x, size.z / shaped.z)};
    const int columns = close ? 28 : 16, rows = close ? 28 : 30;
    std::vector<SceneVertex> grid(std::size_t(columns + 1) * (rows + 1));
    std::vector<bool> lit(grid.size());
    for (int r = 0; r <= rows; ++r)
        for (int c = 0; c <= columns; ++c) {
            const Vec ray = ahead + side * (left + (right - left) * c / columns) + along * (bottom + (top - bottom) * r / rows);
            const auto raw = inside(ray);
            const auto to = glm::normalize(raw);
            plume.turbulence =
                valueNoise(glm::vec2(std::atan2(to.x, to.z) * 15, std::atan2(std::sqrt(to.x * to.x + to.z * to.z), to.y) * 7 - clock)) * float(multiplier);
            const auto hit = plume.trace(from, to);
            // Where the flame starts along this ray, so what stands in front of it hides it.
            const double depth = hit.entry < 1e8f ? std::max(double(hit.entry) / double(glm::length(raw)), 0.12) : 1.0 * distance;
            const std::size_t at = std::size_t(r) * (columns + 1) + c;
            const glm::vec3 light = glm::vec3(hit.light) * std::clamp(hit.light.a, 0.f, 1.f) * float(glow);
            lit[at] = light.b > 1 / 512.f;
            grid[at] = {glm::vec3(camera + ray * depth - origin), {.5f, .5f}, glm::vec4(glm::min(light, glm::vec3(1)), 1)};
        }
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < columns; ++c) {
            const std::size_t a = std::size_t(r) * (columns + 1) + c, b = a + 1, d = a + columns + 1, e = d + 1;
            if (!lit[a] && !lit[b] && !lit[d] && !lit[e]) continue;
            for (const auto i : {a, b, e, a, e, d}) out.push_back(grid[i]);
        }
}
}

void buildShip(Model const& model, Pose const& pose, Light const& light, Vec origin, Vec camera, double seconds, ShipMesh& out) {
    const auto bones = posedParts(model, pose);
    const glm::dmat3 turn = glm::mat3_cast(pose.rotation);
    const glm::mat3 turned(turn);
    const glm::vec3 at(pose.position - origin), toSun(light.toSun);
    // base.fsh, per face: wrapped light plus ambient.
    const float wrap = light.planet ? 0.55f : 0.3514823f, ambient = light.planet ? 0.2f : 0.03f;
    for (std::size_t i = 0; i < model.parts.size(); ++i) {
        const auto& corners = model.parts[i].corners;
        const glm::mat3 spun = turned * glm::mat3(bones[i]);
        const auto place = [&](Model::Corner const& c) { return turned * glm::vec3(bones[i] * glm::vec4(c.position, 1)) * float(modelScale) + at; };
        for (std::size_t t = 0; t + 3 <= corners.size(); t += 3) {
            SceneVertex face[3], lamp[3];
            for (int k = 0; k < 3; ++k) {
                const auto& c = corners[t + k];
                const glm::vec3 normal = glm::normalize(spun * c.normal);
                const float diffuse = std::max((glm::dot(normal, toSun) + wrap) / (1 + wrap), 0.f);
                const float shade = std::min((ambient + diffuse * 1.5f) / float(hullGain), 1.f);
                const glm::vec3 p = place(c);
                face[k] = {p, c.uv, {shade, shade, shade, 1}};
                lamp[k] = {p + normal * 0.004f, c.uv, {1, 1, 1, 1}};
            }
            // Seen from both sides, as the glass and the thin plates are.
            for (const int k : {0, 1, 2, 0, 2, 1}) out.hull.push_back(face[k]);
            for (const auto& corner : lamp) out.lamps.push_back(corner); // That material draws both sides itself.
        }
    }

    const double forwardFade = 1 - smooth(clamp01(ease(pose.reversal) / 0.2));
    for (const auto& thruster : thrusters) {
        const double power = thruster.reverse ? smooth(clamp01(pose.reverse)) * pose.brake : pose.throttle * forwardFade * (1 + 0.3 * pose.boost);
        if (power <= 0.01) continue;
        // The nozzle's y axis points back into the ship.
        glm::dmat3 basis(Vec(1, 0, 0), Vec(0, 0, -thruster.exhaust), Vec(0, thruster.exhaust, 0));
        Vec nozzle = thruster.nozzle / 16.0;
        if (!thruster.reverse && model.pod >= 0 && pose.landing > 0) {
            const glm::dmat4 pod(bones[model.pod]);
            nozzle = Vec(pod * glm::dvec4(nozzle, 1));
            basis = glm::dmat3(pod) * basis;
        }
        nozzle = turn * (nozzle * modelScale);
        basis = turn * basis;
        const Vec size = thruster.reverse ? plumeSize : plumeSize * Vec(pose.width, pose.length, pose.width);
        const Vec flow = glm::transpose(basis) * (glm::cross(pose.spin, nozzle) * spinBend + pose.velocity * linearBend);
        buildPlume(pose.position + nozzle, basis, size, power, thruster.reverse ? 1 : pose.glow, Vec(-flow.x, 0, -flow.z), origin, camera, seconds, out.plume);
    }
}

// ---- The camera -----------------------------------------------------------------------------------
namespace {
constexpr double degree = std::numbers::pi / 180;
constexpr double followRate = 0.16, maxLag = 16 * degree, baseDistance = 7.5, thrustPull = 2, thrustFov = 8, boostFollow = 0.12, superFov = 7, boomFov = 4;
constexpr double turnFollow = 0.08, whipFollow = 0.45, turnHold = 0.8, turnPull = 3.5, burstPush = -1.5, turnFovMax = 8, turnEase = 0.25, burstEase = 0.5;
constexpr double turnPan = 24 * degree, cockpitFollow = 0.3, driftGain = 0.9, driftMax = 2.2, driftEase = 0.12, fovFollow = 0.4, turnDrift = 1.6;

double eased(double rate, double frame) { return 1 - std::exp(-rate * frame); }
double apart(Quat const& a, Quat const& b) { return 2 * std::acos(std::min(1.0, std::abs(glm::dot(a, b)))); }
}

ChaseCamera::Shot ChaseCamera::update(Pose const& pose, View view, double frameTicks, double lookYaw, double lookPitch) {
    const bool cockpit = view == View::Cockpit;
    Quat target = pose.rotation;
    if (!started) {
        started = true;
        current = target;
    }
    const double frame = std::clamp(frameTicks, 0.0, 4.0);
    wave = pose.turn == Turn::Spin ? std::sin(std::numbers::pi * pose.turnProgress) : 0;
    updateShake(pose, frame);
    boost += (clamp01(pose.throttle) - boost) * eased(boostFollow, frame);
    if (pose.turn != Turn::None && lastStage == Turn::None) anchor = current;
    if (pose.turn == Turn::Burst) whipping = true;
    lastStage = pose.turn;
    updateTurn(pose.turn, frame, cockpit);
    if (hold > 0) target = glm::slerp(target, anchor, hold);
    if (pan != 0) target = target * glm::angleAxis(pan, Vec(0, 1, 0));
    double rate = followRate;
    if (whipping) rate = whipFollow;
    else if (cockpit && pose.turn == Turn::Spin) rate = cockpitFollow;
    else if (hold > 0) rate = followRate + (turnFollow - followRate) * hold / turnHold;
    current = glm::slerp(current, target, eased(rate, frame));
    const double angle = apart(current, target);
    const double limit = whipping || hold > 0 || pose.turn != Turn::None ? std::numbers::pi : maxLag;
    if (angle > limit) current = glm::slerp(current, target, 1 - limit / angle);
    if (whipping && pose.turn == Turn::None && angle < maxLag) whipping = false;
    current = glm::normalize(current);

    const Vec right = current * Vec(1, 0, 0), up = current * Vec(0, 1, 0);
    const double side = std::clamp(-glm::dot(pose.velocity, right) * driftGain, -driftMax, driftMax) + turnDrift * wave;
    const double rise = std::clamp(-glm::dot(pose.velocity, up) * driftGain, -driftMax * 0.6, driftMax * 0.6);
    driftX += (side - driftX) * eased(driftEase, frame), driftY += (rise - driftY) * eased(driftEase, frame);
    fov += (thrustFov * boost + superFov * pose.boost + boomFov * kick + turnFov - fov) * eased(fovFollow, frame);

    Shot shot;
    shot.fov = fov;
    shot.rotation = glm::normalize(current * shake * glm::angleAxis(-lookYaw * degree, Vec(0, 1, 0)) * glm::angleAxis(-lookPitch * degree, Vec(1, 0, 0)));
    if (view == View::Front) shot.rotation = shot.rotation * glm::angleAxis(std::numbers::pi, Vec(0, 1, 0));
    shot.pivot = pose.position + pose.rotation * (seat + Vec(0, riderEye, 0));
    shot.position = shot.pivot;
    if (!cockpit) {
        shot.pivot += right * driftX + up * driftY;
        shot.position = shot.pivot + shot.rotation * Vec(0, 0, baseDistance + thrustPull * boost + pull);
    }
    return shot;
}

void ChaseCamera::updateTurn(Turn stage, double frame, bool cockpit) {
    const bool turning = stage == Turn::Spin;
    const double holdTarget = turning && !cockpit ? turnHold : 0;
    const double pullTarget = cockpit ? 0 : turning ? turnPull * (0.5 + 0.5 * wave) : stage == Turn::Burst ? burstPush : 0;
    const double step = eased(turnEase, frame);
    hold += (holdTarget - hold) * (stage == Turn::Burst ? eased(burstEase, frame) : step);
    pull += (pullTarget - pull) * step;
    turnFov += (turnFovMax * wave - turnFov) * step;
    pan += ((cockpit ? 0 : turnPan * wave) - pan) * step;
    if (hold < 0.001) hold = 0;
    if (std::abs(pan) < 0.001) pan = 0;
}

// ShipCameraShake: the boost rumbles, and its boom kicks twice.
void ChaseCamera::updateShake(Pose const& pose, double frame) {
    const auto punch = [](double age) {
        const double echo = age - 12;
        return clamp01(age / 2) * std::exp(-age / 10) + (echo > 0 ? 0.5 * std::exp(-echo / 10) : 0);
    };
    const double burst = pose.boomed ? punch(pose.burstAge) : 0;
    if (pose.boost <= 0 && burst <= 0.001 && wave <= 0.01) {
        kick = 0, shaken = Vec(0), shake = Quat(1, 0, 0, 0);
        return;
    }
    kick = burst;
    const double size = (0.5 * pose.boost + 0.5 * pose.charge * pose.charge + 1.6 * burst + 0.5 * wave) * degree;
    clock += frame;
    const auto sway = [&](double slow, double fast) { return 0.6 * std::sin(clock * slow) + 0.4 * std::sin(clock * fast + 1.7); };
    const Vec target(sway(0.83, 2.11) * size, sway(1.07, 1.73) * size, sway(1.31, 2.57) * size * 0.5);
    shaken += (target - shaken) * eased(1.2, frame);
    shake = glm::angleAxis(shaken.x, Vec(1, 0, 0)) * glm::angleAxis(shaken.y, Vec(0, 1, 0)) * glm::angleAxis(shaken.z, Vec(0, 0, 1));
}
}
