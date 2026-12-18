#pragma once
#include <glm/gtc/quaternion.hpp>
#include <glm/mat3x3.hpp>
#include <glm/vec3.hpp>

#include <functional>
#include <optional>
#include <vector>

// How Cosmic Horizons' Steel Ship flies (AdvancedController, FlightMath, SpaceshipCollision,
// PlanetEntry, PlanetFrame, SpaceShipInputState and the per-tick half of ShipEffects and
// ShipAnimation), one step a game tick. No game types here.
//
// A ship's rotation turns its own axes into the world's: x right, y up, -z ahead.
namespace cosmos::flight {
using Vec = glm::dvec3;
using Quat = glm::dquat;

struct Box {
    Vec low, high;
};
// The block collision boxes that touch the region from `low` to `high`.
using Obstacles = std::function<std::vector<Box>(Vec low, Vec high)>;

// ---- What the pilot does ----
struct Axes {
    double pitch = 0, yaw = 0, roll = 0; // -1..1: nose up, nose left, roll left.
    double throttle = 0, brake = 0, boost = 0;
};
struct Keys {
    bool up = false, down = false, left = false, right = false; // W, S, A, D.
    bool throttle = false, brake = false, sprint = false;       // Space, X, Ctrl.
};
// The mouse as a stick that returns to the middle (SpaceShipInputState).
class Stick {
public:
    void look(double yawDegrees, double pitchDegrees); // As the view would have turned.
    void advance();                                    // Once a tick.
    double roll() const, pitch() const;
    void reset() { *this = {}; }

private:
    double pendingRoll = 0, pendingPitch = 0, stickRoll = 0, stickPitch = 0;
};
// InputEvents: in space the mouse pitches and rolls, A and D turn; hovering, the mouse pitches and
// turns, A and D roll, and the pitch keys swap.
Axes axes(Keys const& keys, Stick const& stick, bool space, bool landing);

// ---- Planets in space (PlanetEntry, PlanetFrame) ----
struct Planet {
    int id = -1;
    Vec center{};
    glm::dmat3 rotation{1};
    double edge = 1, horizon = 1000; // Cube edge; height of the way back to space in its dimension.

    double surface() const { return edge / 2; }
    double entry() const { return edge * 0.6; } // Its dimension box is 1.2 times the cube.
    double escape() const { return entry() * 0.97; }
    double approach() const;
    double arrivalHeight() const;
    double landing() const;
    double reach(Vec point) const; // The largest of the point's coordinates in the planet's frame.
};
struct Face {
    int axis = 1, sign = 1;
    bool operator==(Face const&) const = default;
};
Face faceOf(Planet const& planet, Vec point, std::optional<Face> held);
Vec normalOf(Planet const& planet, Face face);
// Turns space into the planet's own world: the face under the ship becomes flat ground.
Quat alignment(Planet const& planet, Vec point, std::optional<Face> held);
// And back: up becomes the direction from the planet to its sun.
Quat spaceAlignment(Vec toSun);

// ---- The ship ----
inline constexpr double modelScale = 1.25;
inline constexpr Vec seat{0, 0.03, 0.2}; // The rider's feet.
inline constexpr Vec exitPoint{0, 2.4, 0.2};
inline constexpr double riderEye = 1.62;

struct World {
    bool space = false;
    double gravity = 1;
    std::optional<Planet> planet; // In space: the nearest planet one can land on, if near enough.
    Obstacles obstacles;
};

enum class Turn { None, Spin, Burst };

// Everything the picture of a ship needs, at one tick. Two of them blend (`mix`).
struct Pose {
    Vec position{}, velocity{};
    Quat rotation{1, 0, 0, 0};
    Vec spin{}; // Turn since the last tick (rotation vector, world axes).
    double landing = 0, reversal = 0;
    Turn turn = Turn::None;
    double turnProgress = 0;
    // ShipEffects.Frame
    double boost = 0, brake = 0, throttle = 0, charge = 0, reverse = 0, width = 1, length = 1, glow = 1, burstAge = 1000;
    bool boomed = false;
    // ShipAnimation
    double cabin = 0, pitch = 0, yaw = 0, roll = 0, seated = 0, stickThrottle = 0, stickBoost = 0;
    bool landedCabin = false;
};
Pose mix(Pose const& a, Pose const& b, double t);

class Ship {
public:
    Vec position{}, velocity{};
    Quat rotation{1, 0, 0, 0};

    // One tick: control, movement and collision, then effects and animation.
    void step(World const& world, Axes const& axes, bool piloted);
    bool startTurn(World const& world, bool piloted); // The 180 degree turn (Ctrl+X).

    double throttle() const { return throttleLevel; }
    double reverse() const { return reverseLevel; }
    double boost() const { return boostLevel; }
    double landing() const { return landingLevel; }
    bool engaged() const { return landingEngaged; } // Hovering over a surface, or coming down to one.
    bool locked() const { return landingLocked; }   // Just came up from a planet: no landing yet.
    Turn turn() const { return turnStage; }

    // Set when the ship has come down far enough to enter the planet's dimension.
    struct Request {
        int planet;
        Quat align;
    };
    std::optional<Request> takeRequest();
    // Arriving in another dimension: velocity and rotation turned by `align`, landing gear out.
    void arrive(Vec at, Quat align, bool space);
    void settle(); // Standing on a planet: gear out, as Spaceship.markLanded.

    Pose pose() const { return current; }
    void resetPose(bool piloted);

private:
    void advanceTurn();
    void advanceLanding(World const& world);
    void flyLanding(World const& world, Axes const& axes);
    void beginLanding(Vec normal, bool space);
    void followSurface(Vec normal);
    void orient(World const& world);
    void drift(World const& world, Vec normal);
    void requestLanding(World const& world);
    void advanceReverse(bool space, Axes const& axes);
    void advanceBoost(bool space, Axes const& axes);
    void turnHull(World const& world);
    void propel();
    void idle(World const& world);
    void move(World const& world);
    void advancePose(Axes const& axes, bool piloted, Vec before, Quat rotationBefore);
    bool transforming() const { return landingLevel > 0 && landingLevel < 1; }

    double pitchRate = 0, yawRate = 0, rollRate = 0, throttleLevel = 0, reverseLevel = 0, boostLevel = 0, landingLevel = 0;
    bool landingEngaged = false, reverseOpening = false, reverseWanted = false, reverseSpent = false;
    Turn turnStage = Turn::None;
    double turnTicks = 0, turnFlipFrom = 0;
    bool burstPending = false;
    Quat turnStart{1, 0, 0, 0}, landingBase{1, 0, 0, 0}, landingFrom{1, 0, 0, 0};
    bool landingBased = false, landingLocked = false;
    double landingBlend = 0, landingPitch = 0, landingRoll = 0, arrivalRadial = 0, carrySpeed = 0;
    int landingCooldown = 0, arrivalTicks = 0, landingTicks = 0, facePlanet = -1;
    std::optional<Face> landingFace;
    std::optional<Request> request;

    Pose current;
    bool posed = false;
    int held = 0, emptyTicks = 0, seatedTicks = 0;
    double burstAge = 1000;
    bool manualBurst = false;
};

// ---- Collision (OrientedBox, SpaceshipCollision) ----
struct HullBox {
    Vec center, half; // In the ship's frame, scaled.
};
std::vector<HullBox> const& hull(double landingLevel);
Vec collide(Vec position, Quat rotation, double landingLevel, Vec motion, Obstacles const& obstacles);
Vec depenetrate(Vec position, Quat rotation, double landingLevel, Obstacles const& obstacles);
bool blocked(Vec position, Quat rotation, double landingLevel, Obstacles const& obstacles);
}
