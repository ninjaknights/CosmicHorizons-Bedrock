#include "flight/GameCamera.h"

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/matrix.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace cosmos::flight {
Vec cameraStep(glm::dmat4 const& view) { return -(glm::transpose(glm::dmat3(view)) * Vec(view[3])); }

std::optional<GameView> gameView(glm::dmat4 const& before, glm::dmat4 const& projection, ChaseCamera::Shot const& shot, Vec origin, double& up) {
    const glm::dmat3 turn(before);
    const glm::dmat3 unit = glm::transpose(turn) * turn;
    for (int c = 0; c < 3; ++c)
        for (int r = 0; r < 3; ++r)
            if (!(std::abs(unit[c][r] - (c == r)) < 0.01)) return std::nullopt;
    // Which way the game's camera axes point. Its own camera never hangs upside down.
    if (std::abs(turn[1][1]) > 0.2) up = turn[1][1] > 0 ? 1 : -1;
    const double back = projection[2][3] < 0 ? 1 : -1, right = (glm::determinant(turn) > 0 ? 1 : -1) * up * back;
    const glm::dmat3 axes(Vec(right, 0, 0), Vec(0, up, 0), Vec(0, 0, back));
    GameView out{glm::dmat4(axes * glm::transpose(glm::mat3_cast(shot.rotation))), projection, cameraStep(before), {right, up, back}};
    out.view = out.view * glm::translate(glm::dmat4(1), origin - shot.position);
    if (projection[1][1] != 0) {
        const double half = std::atan(1 / std::abs(projection[1][1]));
        const double scale = std::tan(half) / std::tan(std::min(half + shot.fov * std::numbers::pi / 360, 1.45));
        out.projection[0][0] *= scale, out.projection[1][1] *= scale;
    }
    return out;
}

glm::dmat4 riderTransform(Pose const& pose, Vec origin, Vec feet) {
    // Yaw 180 is the ship's own -z, so the body needs no further turn.
    return glm::translate(glm::dmat4(1), pose.position + pose.rotation * seat - origin) * glm::dmat4(glm::mat3_cast(pose.rotation)) *
           glm::translate(glm::dmat4(1), origin - feet);
}

bool planesMatch(FrustumData const& f, glm::dmat4 const& clip) {
    const auto row = [&](int r) { return glm::dvec4(clip[0][r], clip[1][r], clip[2][r], clip[3][r]); };
    for (int p = 0; p < 6; ++p) {
        const glm::dvec4 plane(f[p * 4], f[p * 4 + 1], f[p * 4 + 2], f[p * 4 + 3]);
        const double size = glm::length(glm::dvec3(plane));
        if (!(size > 1e-6)) return false;
        bool found = false;
        for (int axis = 0; axis < 3; ++axis)
            for (const double sign : {1.0, -1.0, 0.0}) {
                auto is = sign == 0 ? row(2) : row(3) + row(axis) * sign;
                const double length = glm::length(glm::dvec3(is));
                if (length < 1e-9) continue;
                const double agree = std::abs(glm::dot(glm::dvec3(is) / length, glm::dvec3(plane) / size));
                found |= agree > 0.999;
            }
        if (!found) return false;
    }
    return true;
}
FrustumData moved(FrustumData const& old, glm::dmat4 const& before, glm::dmat4 const& after) {
    FrustumData out = old;
    const glm::dmat4 back = glm::inverse(before) * after, forth = glm::inverse(after) * before;
    for (int p = 0; p < 6; ++p) {
        const glm::dvec4 plane = glm::dvec4(old[p * 4], old[p * 4 + 1], old[p * 4 + 2], old[p * 4 + 3]) * back;
        const double size = glm::length(glm::dvec3(old[p * 4], old[p * 4 + 1], old[p * 4 + 2])) / std::max(glm::length(glm::dvec3(plane)), 1e-12);
        for (int i = 0; i < 4; ++i) out[p * 4 + i] = float(plane[i] * size);
    }
    // The rest only if it really is the corners.
    bool corners = true;
    for (int c = 0; c < 8 && corners; ++c) {
        const auto at = before * glm::dvec4(old[24 + c * 3], old[25 + c * 3], old[26 + c * 3], 1);
        corners = std::abs(std::abs(at.x / at.w) - 1) < 0.05 && std::abs(std::abs(at.y / at.w) - 1) < 0.05;
    }
    for (int c = 0; c < 8 && corners; ++c) {
        const auto at = forth * glm::dvec4(old[24 + c * 3], old[25 + c * 3], old[26 + c * 3], 1);
        for (int i = 0; i < 3; ++i) out[24 + c * 3 + i] = float(at[i] / at.w);
    }
    return out;
}
}
