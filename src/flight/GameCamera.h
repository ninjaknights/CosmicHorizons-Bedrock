#pragma once
#include "flight/ShipModel.h"

#include <glm/mat4x4.hpp>

#include <array>
#include <cstddef>
#include <optional>

// The ship's camera and rider in the shape the game wants them: matrices and frustums. No game
// types here. The game's view matrix takes world positions relative to the player's eyes ("origin").
namespace cosmos::flight {
struct GameView {
    glm::dmat4 view, projection;
    Vec step; // Where the game's own camera stood, from its origin.
    Vec axes; // The signs of its camera's right, up and back.
};
// Puts a shot into the game's camera: `before` and `projection` are the game's own. `up` remembers
// which way its camera's up axis counts. Nothing if the matrix isn't a plain camera.
std::optional<GameView> gameView(glm::dmat4 const& before, glm::dmat4 const& projection, ChaseCamera::Shot const& shot, Vec origin, double& up);
Vec cameraStep(glm::dmat4 const& view);

// A frustum as the game keeps it: six planes (normal, distance), then four near and four far corners.
using FrustumData = std::array<float, 48>;
bool planesMatch(FrustumData const& frustum, glm::dmat4 const& clip); // clip: projection * view.
// The same frustum once the camera has changed from `before` to `after` (projection * view).
FrustumData moved(FrustumData const& old, glm::dmat4 const& before, glm::dmat4 const& after);

// Takes a rider drawn upright at `feet` and facing north (yaw 180) to the pilot's seat.
glm::dmat4 riderTransform(Pose const& pose, Vec origin, Vec feet);
}
