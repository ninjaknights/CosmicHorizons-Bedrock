#pragma once
#include <filesystem>
#include <glm/mat3x3.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cosmos {
// The universe is read from the Cosmic Horizons data files (data/cosmos/universe in the Java mod,
// shipped as <mod>/cosmos/universe). Each star system is its own dimension. Positions and sizes
// are in blocks; Cosmic Horizons places systems on y = 0, this port lifts them by systemLift so
// no body reaches the void-damage zone.
inline constexpr double systemLift = 8000;

// Times are in game ticks (20 per second): the world's server tick count, which both the renderer
// and /planet read. Cosmic Horizons' bodies stand still and don't turn, and so do these: a ship
// can't hover over, leave or land on a planet that moves away under it. Orbit and spin stay 0.
inline constexpr double earthDay = 24000;   // One Minecraft day.

struct Atmosphere {
    // Per-channel wavelengths in nanometres. Shorter ones scatter more, as (400 / lambda)^4.
    glm::dvec3 wavelength;
    double thickness; // Shell edge = planet edge * (1 + thickness); Cosmic Horizons always uses 0.2.
    double falloff;   // Density decay with height; higher hugs the surface.
    double scatter;   // Overall scattering strength.
};

struct Clouds {
    double density; // Shape threshold: higher means fewer clouds.
    double size;    // Feature size; the noise frequency is 4.6 / size.
    double wind;    // Stretches the clouds east-west.
    glm::dvec4 color;
    double speed = 0; // Drift around the planet: 0.02 * speed radians a tick.
    double morph = 0; // How fast they change shape, as a multiple of speed.
};

struct RingParticles {
    int count;     // Most particles around the camera at once.
    double size;   // Edges run up to 0.036 of this, in blocks.
    double height; // Thickness of the particle layer, in blocks.
    double lod;    // How far from the camera particles are drawn, in blocks.
    std::string texture; // Six faces of a particle, three across and two down.
};

// A square ring in the plane of its own rotation, centred on its planet.
struct Ring {
    double inner, outer;  // Half-widths in blocks (Cosmic Horizons gives full widths).
    glm::dvec3 rotation;  // Degrees, as Cosmic Horizons model rotations.
    std::string texture;  // N x 1 strip from the inner to the outer edge; alpha opens the gaps.
    std::optional<RingParticles> particles;
};

struct Accretion {
    double speed, scale, twist;
};

enum class BodyKind { Star, BlackHole, Planet };

// A body's own dimension, from its "dimension" block: walking into the body takes you there, and
// climbing above the horizon brings you back to space.
struct Landing {
    std::string dimension; // e.g. "cosmos:moon", or "minecraft:overworld" for Earth.
    double gravity = 1;    // Times overworld gravity.
    double horizon = 1000; // Height of the way back to space.
};

// What a planet's own sky shows, from its "sky" block (Cosmic Horizons SkyRenderer). Angles are
// degrees; anything with a speed turns that many degrees per degree of the day.
struct SkyBody {
    std::string object;     // Body id, e.g. "earth" (the file name in "solar_system/planet/earth").
    double scale = 1;       // Edge = scale * render distance * (2 for stars, 1 for planets).
    int phases = 0;         // Days per cycle of phases; 0 keeps the sun's light.
    glm::dvec3 rotation{};  // The cube's own model rotation.
    glm::dvec3 orbitRotation{}, orbitSpeed{};
    double distance = 1;    // Times twice the render distance.
};
enum class SkyFade { Never, Day, Night };
struct SkyAir {
    glm::dvec3 day{0.5, 0.7, 1}, night{0}, glow{1}, haze{1};
    double density = 1;
};
// Meteor events on a body (its "weather" "meteor" block, CosmosWeatherManager): every `timer`
// ticks a shower starts with chance `shower` and a crash with chance `crash`.
struct MeteorWeather {
    double shower = 0, crash = 0;
    int timer = 0, bunches = 0, bunchSize = 1, randoms = 0;
    bool atmosphere = false; // Burning through air: fires where they land.
};

// Storms on a body (its "weather" "storm" block, CosmosStormManager): every `timer` ticks one
// roll picks thunder, a tornado or a twister by these chances, stacked in that order.
struct StormWeather {
    double twister = 0, tornado = 0, thunder = 0;
    glm::dvec3 color{1};
    int timer = 0;
};

// Aurora on a body (its "weather" "aurora" block, Aurora): curtain colours from the top down,
// how much of the curtain the gradient keeps lit, and the biomes it shows over ("#" for a tag;
// none: everywhere).
struct AuroraWeather {
    glm::dvec3 top{0}, upper{0, 0.15, 0.3}, mid{0, 0.55, 0.35}, bottom{0.1, 0.9, 0.45};
    double gradient = 0.04;
    std::vector<std::string> biomes;
};

struct PlanetSky {
    glm::dvec3 boxRotation{}, boxSpeed{};
    SkyFade fade = SkyFade::Never; // When the skybox fades out (DAY: in daylight).
    bool meteors = false;
    std::optional<SkyAir> air; // No air: a black sky with the skybox always shown.
    std::vector<SkyBody> bodies;
};

struct Body {
    std::string id;   // File name, e.g. "earth".
    std::string name; // Display name.
    BodyKind kind = BodyKind::Planet;
    glm::dvec3 center{}; // At tick 0, lifted.
    double edge = 1;     // Cube edge (model scale).
    glm::dvec3 rotation{}; // Degrees, applied as Ry(-y) Rx(x) Rz(-z).
    int parent = -1;     // Body this one orbits, or -1 for a fixed body.
    int light = -1;      // Star that lights this body.
    double orbit = 0;    // Orbital period, counterclockwise seen from above; 0 stands still.
    double spin = 0;     // Rotation period about the body's own y axis; 0 does not turn.
    double temperature = 5800; // Kelvin, for stars and black holes.
    std::optional<Atmosphere> atmosphere;
    std::optional<Clouds> clouds;
    std::optional<Accretion> accretion;
    std::vector<Ring> rings;
    std::optional<Landing> landing;
    std::optional<PlanetSky> sky;
    std::optional<MeteorWeather> meteors;
    std::optional<StormWeather> storms;
    std::optional<AuroraWeather> aurora;
    std::string albedo; // Texture paths relative to the textures root ("" when none).
    std::string night;
    std::string normal, specular, flow, emissive; // Used by close-up surfaces (SurfaceDetail).
};

struct Skybox {
    float seed = 0;
    bool custom = false; // Generated skyboxes use the default colours and start point.
    glm::vec3 core{1.0f, 0.98f, 0.9f}, middle{0.74f, 0.65f, 0.8f}, edge{0.25f, 0.35f, 0.6f};
    float distance = 0.47f; // Where the galaxy march starts along x.
    glm::dvec3 orientation{0, 135, -23}; // Degrees: Ry(y) Rx(x) Rz(z) from galaxy to world.
};

struct StarSystem {
    std::string id;        // Folder name, e.g. "solar_system".
    std::string name;
    std::string dimension; // e.g. "cosmos:solar_system".
    double gravity = 0;    // In the system's own space: none.
    Skybox sky;
    std::vector<Body> bodies;

    int find(std::string_view bodyId) const;
};

struct Universe {
    std::vector<StarSystem> systems;
    std::vector<std::string> problems; // Files that could not be read, unknown parents and so on.

    StarSystem const* byDimension(std::string_view dimension) const;
};

// Reads every <system>/<system>.json under `root` and the bodies in its subfolders. Systems come
// in Cosmic Horizons order (the solar system first), then any others by name.
Universe loadUniverse(std::filesystem::path const& root);

// The universe used by the game, loaded on first use from <mod>/cosmos/universe.
Universe const& universe();
void setUniverseRoot(std::filesystem::path root);

// Cosmic Horizons model rotation: Ry(-y) * Rx(x) * Rz(-z), degrees.
glm::dmat3 modelRotation(glm::dvec3 degrees);

// Where a body is and how it is turned at a given tick.
glm::dvec3 bodyCenter(StarSystem const& system, std::size_t body, double ticks);
glm::dmat3 bodyRotation(StarSystem const& system, std::size_t body, double ticks);

// A body's light source position at a tick, or its own center if it has none.
glm::dvec3 lightCenter(StarSystem const& system, std::size_t body, double ticks);
}
