#pragma once
#include "flight/ShipFlight.h"
#include "rendering/meshes/SpaceMeshes.h"

#include <glm/mat4x4.hpp>

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// The Steel Ship as Cosmic Horizons draws it (ShipRenderer with its base shader, ShipAnimation,
// ThrustRenderer with the ion plume shader). No game types here.
namespace cosmos::flight {
// cosmos/ship.json, made from models/ship/t1.glb by tools/build_packs.py.
struct Model {
    struct Corner {
        glm::vec3 position;
        glm::vec2 uv;
        glm::vec3 normal;
    };
    struct Part {
        std::string name;
        std::vector<Corner> corners; // Three a triangle, at rest, in model units.
    };
    struct Track {
        int part;
        std::vector<glm::mat4> frames; // From the rest pose.
    };
    struct Animation {
        double duration = 1;
        std::vector<Track> tracks;
    };
    std::vector<Part> parts;
    std::vector<Animation> animations; // In the file's order (ShipAnimation's numbers).
    int pod = -1;                      // The part that carries the main thrusters ("Rear").

    // Where a part is at `seconds`, or nullptr when the animation leaves it at rest.
    std::optional<glm::mat4> at(int animation, int part, double seconds) const;
};
std::optional<Model> loadModel(std::filesystem::path const& file);

// ShipAnimation.merge: each part follows the first animation that moves it.
std::vector<glm::mat4> posedParts(Model const& model, Pose const& pose);

struct Light {
    Vec toSun{0, 1, 0}; // Unit, in the world.
    bool planet = false; // Softer shade on the ground.
};
struct ShipMesh {
    std::vector<SceneVertex> hull;  // Cut-out, textured with the albedo (brightened by hullGain).
    std::vector<SceneVertex> lamps; // Additive, textured with the emissive picture.
    std::vector<SceneVertex> plume; // Additive, untextured.
    void clear() { hull.clear(), lamps.clear(), plume.clear(); }
};
// Light up to 1.5 times the texture: the texture carries the factor, as vertex colours stop at 1.
inline constexpr double hullGain = 1.7;

// Adds a ship, relative to `origin`, as seen from `camera` (both in the world). `seconds` drives the
// flames' flicker.
void buildShip(Model const& model, Pose const& pose, Light const& light, Vec origin, Vec camera, double seconds, ShipMesh& out);

// The chase camera and the cockpit view (ShipCameraLag, ShipCameraShake, SpaceshipRider, CameraMixin).
enum class View { Cockpit, Behind, Front };
class ChaseCamera {
public:
    struct Shot {
        Vec position;  // Where the camera is; the caller pulls it in front of blocks in the way.
        Vec pivot;     // What it swings around: the pilot's eyes.
        Quat rotation; // Looks along its own -z.
        double fov;    // Added to the field of view, in degrees.
    };
    // `frameTicks` since the last call; look is the pilot's own head turn (free look), in degrees.
    Shot update(Pose const& pose, View view, double frameTicks, double lookYaw, double lookPitch);
    void turn(Quat const& align) { current = glm::normalize(align * current); } // Into another dimension.
    void reset() { *this = {}; }
    bool active() const { return started; }

private:
    void updateTurn(Turn stage, double frame, bool cockpit);
    void updateShake(Pose const& pose, double frame);

    bool started = false, whipping = false;
    Quat current{1, 0, 0, 0}, anchor{1, 0, 0, 0}, shake{1, 0, 0, 0};
    Turn lastStage = Turn::None;
    double boost = 0, fov = 0, hold = 0, pull = 0, turnFov = 0, wave = 0, pan = 0, driftX = 0, driftY = 0;
    double kick = 0, clock = 0;
    Vec shaken{};
};
}
