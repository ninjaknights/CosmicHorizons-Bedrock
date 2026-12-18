#pragma once
#include "flight/ShipFlight.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

class Actor;
class Level;
class Player;

namespace cosmos {
// The Cosmic Horizons Steel Ship. The entity and its item come from the pack, but the entity only
// marks the place and carries the pilot: flight::Ship flies it here, on the server thread, and
// ShipView draws it. Controls as in Cosmic Horizons: Space thrusts (lifts while hovering), X burns
// backwards, Ctrl with Space boosts, Ctrl+X turns around, W, A, S, D and the mouse steer, V looks
// around freely. Keys and mouse are this client's, so only the host can fly.
bool installShips();
void removeShips();

// Per server tick: flies every ship.
void updateShips(::Level& level, std::uint64_t tick);

bool isShip(::Actor const& actor);

// ---- Changing dimension (see Landing) ----
// Set once the pilot has brought the ship down far enough: the body's index in its star system.
std::optional<flight::Ship::Request> takeShipRequest(::Actor const& ship);
flight::Vec shipPosition(::Actor const& ship);
// Keeps a ship's flight for its pilot and removes the entity: Bedrock can't move an entity with its
// rider between dimensions.
void stowShip(::Player& pilot, ::Actor& ship);
struct Arrival {
    flight::Vec position;
    flight::Quat align;
    bool space;
};
// A new ship at its arrival point with the pilot seated: its id, or nothing while the chunks aren't
// loaded yet. It hangs still until `holdShip` lets it go.
std::optional<std::int64_t> boardNewShip(::Player& player, Arrival const& arrival);
// Bedrock may take a player off their vehicle again while the dimension loads, on either side.
enum class Seat { Gone, Out, Unseen, Loading, Taken }; // No ship; not riding; riding, but not for the client; no picture yet.
Seat seatOf(::Player& player, std::int64_t ship);
void seatAgain(::Player& player, std::int64_t ship);
void holdShip(std::int64_t ship, bool hold);
// Gives the ship back as an item when it can't be brought along.
void returnShip(::Player& player);

void clearShips();

// ---- For the picture (any thread) ----
struct ShipSight {
    std::int64_t id;
    flight::Pose pose;
    std::optional<flight::Quat> arrival; // How the world turned when it last changed dimension.
};
// Moves the picture's clock on; once a frame. Every ship is then seen at that moment.
void advanceShipClock(double seconds);
double shipClockBehind(); // The picture's distance from the newest tick.
std::vector<ShipSight> shipsIn(int dimension, std::string const& name);
std::optional<ShipSight> shipSight(std::int64_t id);

// The pilot's view turned by the mouse, in degrees, as the game would have turned it.
void steerShip(double yaw, double pitch, double seconds);
// The pilot's head while looking around freely (degrees), eased back afterwards.
struct HeadTurn {
    double yaw = 0, pitch = 0;
};
HeadTurn pilotHead();
// A menu opened: key releases won't be heard.
void releaseShipKeys();
// The ship this client's player rides as the client sees it, once a frame (0: none).
void noteRidden(std::int64_t ship);
}
