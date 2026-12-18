#pragma once
#include "integration/minecraft/Ship.h"

#include <glm/mat4x4.hpp>

#include <optional>

namespace cosmos {
// The view from a ship (ShipCameraLag, CameraMixin, SpaceshipRider): the camera turns and rolls
// with the hull, from the cockpit or behind it, and the rider sits in the seat whatever way the
// ship points. Both come from hooks on the game's camera and entity drawing.
bool installShipView();
void removeShipView();
void clearShipView();

// The world position drawn at (0, 0, 0) while the ship's camera is in use.
std::optional<flight::Vec> shipViewOrigin();
// What the world pass really draws with. If the game ignored our camera, we stop setting it.
void checkShipView(glm::mat4 const& view);
// Without the camera hook, the picture's clock moves from the world pass.
void noteShipFrame();
}
