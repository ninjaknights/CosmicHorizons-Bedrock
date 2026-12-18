#include "universe/Universe.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <mutex>
#include <nlohmann/json.hpp>
#include <unordered_map>

namespace cosmos {
namespace {
using json = nlohmann::json;

glm::dmat3 about(glm::dvec3 axis, double radians) { return glm::dmat3(glm::rotate(glm::dmat4(1), radians, axis)); }

// Fraction of a turn, kept small so huge tick counts do not lose precision in the angle.
double turn(double ticks, double period) { return period == 0 ? 0 : glm::two_pi<double>() * std::fmod(ticks / period, 1.0); }

double number(json const& object, char const* key, double fallback) {
    const auto it = object.find(key);
    return it != object.end() && it->is_number() ? it->get<double>() : fallback;
}

template <int N>
glm::vec<N, double> vector(json const& object, char const* key, glm::vec<N, double> fallback) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_array() || it->size() < std::size_t(N)) return fallback;
    glm::vec<N, double> result;
    for (int i = 0; i < N; ++i) result[i] = (*it)[std::size_t(i)].is_number() ? (*it)[std::size_t(i)].get<double>() : fallback[i];
    return result;
}

std::string text(json const& object, char const* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// "cosmos:textures/universe/system/x/y.png" -> "universe/system/x/y.png", relative to the textures root.
std::string texturePath(std::string const& resource) {
    constexpr std::string_view prefix = "cosmos:textures/";
    if (resource.starts_with(prefix)) return resource.substr(prefix.size());
    const auto colon = resource.find(':');
    return colon == std::string::npos ? resource : resource.substr(colon + 1);
}

std::optional<json> readJson(std::filesystem::path const& file, std::vector<std::string>& problems) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        problems.push_back("cannot open " + file.generic_string());
        return std::nullopt;
    }
    json value = json::parse(in, nullptr, false, true);
    if (value.is_discarded() || !value.is_object()) {
        problems.push_back("invalid JSON in " + file.generic_string());
        return std::nullopt;
    }
    return value;
}

// java.util.Random, for the skybox orientation of a seed.
class JavaRandom {
    std::uint64_t state;
    int next(int bits) {
        state = (state * 0x5DEECE66Dull + 0xBull) & ((1ull << 48) - 1);
        return int(std::int64_t(state) >> (48 - bits));
    }

public:
    explicit JavaRandom(std::int64_t seed) : state((std::uint64_t(seed) ^ 0x5DEECE66Dull) & ((1ull << 48) - 1)) {}
    float nextFloat() { return float(next(24)) / float(1 << 24); }
};

// SkyboxOrientation: seed 0 has a fixed tilt that frames the solar system's galaxy band; other
// seeds draw theirs from java.util.Random.
glm::dvec3 skyOrientation(std::int64_t seed) {
    if (seed == 0) return {0, 135, -23};
    JavaRandom random(seed);
    const double x = (random.nextFloat() - 0.5) * 60.0;
    const double y = random.nextFloat() * 360.0;
    const double z = (random.nextFloat() - 0.5) * 90.0;
    return {x, y, z};
}

Skybox readSkybox(json const& system) {
    Skybox sky;
    const auto it = system.find("skybox");
    if (it == system.end() || !it->is_object()) return sky;
    const auto& box = *it;
    sky.seed = float(number(box, "seed", 0));
    sky.orientation = skyOrientation(std::int64_t(sky.seed));
    // Generated skyboxes ignore the colours and distance; presets use them.
    if (text(box, "type") == "PRE") {
        sky.custom = true;
        sky.core = glm::vec3(vector<3>(box, "core_color", glm::dvec3(sky.core)));
        sky.middle = glm::vec3(vector<3>(box, "middle_color", glm::dvec3(sky.middle)));
        sky.edge = glm::vec3(vector<3>(box, "edge_color", glm::dvec3(sky.edge)));
        sky.distance = float(number(box, "distance", 0.42));
    }
    return sky;
}

struct Loaded {
    Body body;
    std::string parentPath; // Last path component of "parent".
    std::size_t depth = 0;  // Folder depth inside the system: moons sit in planet/satellite.
};

Loaded readBody(json const& file, std::filesystem::path const& path) {
    Loaded loaded;
    auto& body = loaded.body;
    body.id = path.stem().string();
    body.name = text(file, "name");
    if (body.name.empty()) body.name = body.id;
    const std::string parent = text(file, "parent");
    loaded.parentPath = parent.substr(parent.find_last_of('/') == std::string::npos ? 0 : parent.find_last_of('/') + 1);
    if (file.contains("accretion")) body.kind = BodyKind::BlackHole;
    else if (text(file, "type") == "TEMP" || text(file, "type") == "PRE") body.kind = BodyKind::Star;
    body.temperature = number(file, "temperature", 5800);

    if (const auto model = file.find("model"); model != file.end() && model->is_object()) {
        body.center = vector<3>(*model, "position", glm::dvec3(0)) + glm::dvec3(0, systemLift, 0);
        body.rotation = vector<3>(*model, "rotation", glm::dvec3(0));
        body.edge = std::max(number(*model, "scale", 1), 1.0);
    } else {
        body.center = {0, systemLift, 0};
    }
    // BodyIO: "dimension": {"id", "gravity", "horizon"}.
    if (const auto dimension = file.find("dimension"); dimension != file.end() && dimension->is_object() && !text(*dimension, "id").empty())
        body.landing = Landing{text(*dimension, "id"), number(*dimension, "gravity", 1), number(*dimension, "horizon", 1000)};
    if (const auto weather = file.find("weather"); weather != file.end() && weather->is_object()) {
        if (const auto storm = weather->find("storm"); storm != weather->end() && storm->is_object()) {
            StormWeather s;
            s.twister = number(*storm, "twister", 0);
            s.tornado = number(*storm, "tornado", 0);
            s.thunder = number(*storm, "thunder", 0);
            s.color = vector<3>(*storm, "color", glm::dvec3(1));
            s.timer = int(number(*storm, "timer", 0));
            body.storms = s;
        }
        if (const auto aurora = weather->find("aurora"); aurora != weather->end() && aurora->is_object()) {
            AuroraWeather a;
            a.top = vector<3>(*aurora, "top", a.top);
            a.upper = vector<3>(*aurora, "upper", a.upper);
            a.mid = vector<3>(*aurora, "mid", a.mid);
            a.bottom = vector<3>(*aurora, "bottom", a.bottom);
            a.gradient = number(*aurora, "gradient", a.gradient);
            if (const auto biomes = aurora->find("biomes"); biomes != aurora->end() && biomes->is_array())
                for (const auto& biome : *biomes)
                    if (biome.is_string()) a.biomes.push_back(biome.get<std::string>());
            body.aurora = a;
        }
        if (const auto meteor = weather->find("meteor"); meteor != weather->end() && meteor->is_object()) {
            MeteorWeather m;
            m.shower = number(*meteor, "shower", 0);
            m.crash = number(*meteor, "crash", 0);
            m.timer = int(number(*meteor, "timer", 0));
            m.bunches = int(number(*meteor, "bunches", 0));
            m.bunchSize = int(number(*meteor, "bunchSize", 1));
            m.randoms = int(number(*meteor, "randoms", 0));
            if (const auto air = meteor->find("atmosphere"); air != meteor->end() && air->is_boolean()) m.atmosphere = air->get<bool>();
            body.meteors = m;
        }
    }
    // Sky (BodyIO / SkyIO): "skybox" {rotation, speed, fade, meteors}, "atmosphere", "bodies".
    if (const auto sky = file.find("sky"); sky != file.end() && sky->is_object()) {
        PlanetSky out;
        if (const auto box = sky->find("skybox"); box != sky->end() && box->is_object()) {
            out.boxRotation = vector<3>(*box, "rotation", glm::dvec3(0));
            out.boxSpeed = vector<3>(*box, "speed", glm::dvec3(0));
            const auto fade = text(*box, "fade");
            out.fade = fade == "DAY" ? SkyFade::Day : fade == "NIGHT" ? SkyFade::Night : SkyFade::Never;
            if (const auto meteors = box->find("meteors"); meteors != box->end() && meteors->is_boolean()) out.meteors = meteors->get<bool>();
        }
        if (const auto air = sky->find("atmosphere"); air != sky->end() && air->is_object()) {
            SkyAir a;
            a.day = vector<3>(*air, "day", a.day);
            a.night = vector<3>(*air, "night", a.night);
            a.glow = vector<3>(*air, "glow", a.glow);
            a.haze = vector<3>(*air, "haze", a.haze);
            a.density = number(*air, "density", 1);
            out.air = a;
        }
        if (const auto bodies = sky->find("bodies"); bodies != sky->end() && bodies->is_array()) {
            for (const auto& entry : *bodies) {
                if (!entry.is_object()) continue;
                SkyBody b;
                b.object = text(entry, "object");
                b.object = b.object.substr(b.object.find_last_of('/') == std::string::npos ? 0 : b.object.find_last_of('/') + 1);
                b.scale = number(entry, "scale", 1);
                b.phases = int(number(entry, "phases", 0));
                b.rotation = vector<3>(entry, "rotation", glm::dvec3(0));
                if (const auto orbit = entry.find("orbit"); orbit != entry.end() && orbit->is_object()) {
                    b.orbitRotation = vector<3>(*orbit, "rotation", glm::dvec3(0));
                    b.orbitSpeed = vector<3>(*orbit, "speed", glm::dvec3(0));
                    b.distance = number(*orbit, "distance", 1);
                }
                if (!b.object.empty()) out.bodies.push_back(std::move(b));
            }
        }
        body.sky = std::move(out);
    }
    if (const auto accretion = file.find("accretion"); accretion != file.end() && accretion->is_object())
        body.accretion = Accretion{number(*accretion, "speed", 0.095), number(*accretion, "scale", 1.3), number(*accretion, "twist", 3.5)};
    if (const auto textures = file.find("textures"); textures != file.end() && textures->is_object()) {
        if (const auto albedo = text(*textures, "albedo"); !albedo.empty()) body.albedo = texturePath(albedo);
        if (const auto night = text(*textures, "night"); !night.empty()) body.night = texturePath(night);
        if (const auto normal = text(*textures, "normal"); !normal.empty()) body.normal = texturePath(normal);
        if (const auto specular = text(*textures, "specular"); !specular.empty()) body.specular = texturePath(specular);
        if (const auto flow = text(*textures, "flow"); !flow.empty()) body.flow = texturePath(flow);
        if (const auto emissive = text(*textures, "emissive"); !emissive.empty()) body.emissive = texturePath(emissive);
    }
    if (const auto air = file.find("atmosphere"); air != file.end() && air->is_object()) {
        // The shell is always 1.2x the planet in Cosmic Horizons (ATMOSPHERE_RATIO); "thickness" is unread.
        body.atmosphere = Atmosphere{vector<3>(*air, "wavelength", glm::dvec3(700, 530, 440)), 0.2,
                                     number(*air, "falloff", 3.5), number(*air, "scatter", 20)};
    }
    if (const auto cloud = file.find("cloud"); cloud != file.end() && cloud->is_object()) {
        body.clouds = Clouds{number(*cloud, "density", 0.5), std::max(number(*cloud, "size", 1), 0.001),
                             number(*cloud, "wind", 0), vector<4>(*cloud, "color", glm::dvec4(1)),
                             number(*cloud, "speed", 0.05), number(*cloud, "morph", 0)};
    }
    if (const auto rings = file.find("rings"); rings != file.end() && rings->is_array()) {
        for (const auto& entry : *rings) {
            if (!entry.is_object()) continue;
            Ring ring;
            const auto scale = vector<2>(entry, "scale", glm::dvec2(1, 2));
            ring.inner = std::min(scale.x, scale.y) / 2;
            ring.outer = std::max(scale.x, scale.y) / 2;
            ring.rotation = vector<3>(entry, "rotation", body.rotation);
            ring.texture = texturePath(text(entry, "texture"));
            if (const auto particle = entry.find("particle"); particle != entry.end() && particle->is_object())
                ring.particles = RingParticles{int(number(*particle, "count", 2000)), number(*particle, "size", 180),
                                               number(*particle, "height", 30), number(*particle, "lod", 512),
                                               texturePath(text(*particle, "texture"))};
            if (ring.outer > ring.inner) body.rings.push_back(std::move(ring));
        }
    }
    return loaded;
}

void assignLights(StarSystem& system) {
    auto& bodies = system.bodies;
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        auto& body = bodies[i];
        if (body.kind != BodyKind::Planet) continue;
        for (int at = body.parent, guard = 0; at >= 0 && guard < 64; at = bodies[std::size_t(at)].parent, ++guard) {
            if (bodies[std::size_t(at)].kind == BodyKind::Star) {
                body.light = at;
                break;
            }
        }
        if (body.light >= 0) continue;
        double nearest = 1e300;
        for (std::size_t s = 0; s < bodies.size(); ++s) {
            if (bodies[s].kind != BodyKind::Star) continue;
            const double d = glm::distance(bodies[s].center, body.center);
            if (d < nearest) nearest = d, body.light = int(s);
        }
    }
}

StarSystem loadSystem(std::filesystem::path const& folder, json const& file, std::vector<std::string>& problems) {
    StarSystem system;
    system.id = folder.filename().string();
    system.name = text(file, "name");
    if (system.name.empty()) system.name = system.id;
    if (const auto dimension = file.find("dimension"); dimension != file.end() && dimension->is_object()) {
        system.dimension = text(*dimension, "id");
        system.gravity = number(*dimension, "gravity", 0);
    }
    if (system.dimension.empty()) system.dimension = "cosmos:" + system.id;
    system.sky = readSkybox(file);

    // Bodies live in subfolders (star, planet, planet/satellite, blackhole); sorted for a stable order.
    std::vector<std::filesystem::path> files;
    std::error_code error;
    for (auto it = std::filesystem::recursive_directory_iterator(folder, error); !error && it != std::filesystem::recursive_directory_iterator();
         it.increment(error)) {
        if (it->is_regular_file() && it->path().extension() == ".json" && it->path().parent_path() != folder) files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    std::vector<Loaded> loaded;
    for (const auto& path : files) {
        if (const auto body = readJson(path, problems)) {
            loaded.push_back(readBody(*body, path));
            const auto relative = path.lexically_relative(folder);
            loaded.back().depth = std::size_t(std::distance(relative.begin(), relative.end()));
        }
    }
    // Stars and black holes first, then planets, then moons, so parents come before children.
    const auto rank = [](Loaded const& l) { return l.body.kind == BodyKind::Planet ? l.depth : 0; };
    std::stable_sort(loaded.begin(), loaded.end(), [&](Loaded const& a, Loaded const& b) { return rank(a) < rank(b); });

    std::unordered_map<std::string, int> index;
    for (const auto& l : loaded) {
        index.emplace(l.body.id, int(system.bodies.size()));
        system.bodies.push_back(l.body);
    }
    for (std::size_t i = 0; i < loaded.size(); ++i) {
        auto& body = system.bodies[i];
        const auto& parentPath = loaded[i].parentPath;
        // Stars and black holes stand still, so only planets and moons need their parent.
        if (body.kind != BodyKind::Planet || parentPath == system.id || parentPath.empty()) continue;
        const auto found = index.find(parentPath);
        if (found != index.end() && found->second != int(i)) {
            body.parent = found->second;
            continue;
        }
        // A planet whose parent is missing or itself (Sin in B1400 Centauri) orbits the nearest planet.
        if (body.kind == BodyKind::Planet) {
            double nearest = 1e300;
            for (std::size_t p = 0; p < system.bodies.size(); ++p) {
                if (p == i || system.bodies[p].kind != BodyKind::Planet || system.bodies[p].parent < 0) continue;
                if (system.bodies[std::size_t(system.bodies[p].parent)].kind == BodyKind::Planet) continue;
                const double d = glm::distance(system.bodies[p].center, body.center);
                if (d < nearest) nearest = d, body.parent = int(p);
            }
        }
        problems.push_back(system.id + "/" + body.id + ": unknown parent \"" + parentPath + "\"" +
                           (body.parent >= 0 ? ", orbiting " + system.bodies[std::size_t(body.parent)].id + " instead" : ""));
    }
    // Children of a moon would orbit a moving point; keep parents strictly earlier so bodyCenter terminates.
    for (std::size_t i = 0; i < system.bodies.size(); ++i)
        if (system.bodies[i].parent >= int(i)) {
            problems.push_back(system.id + "/" + system.bodies[i].id + ": parent listed after it, kept still");
            system.bodies[i].parent = -1;
        }
    assignLights(system);
    return system;
}

std::mutex rootMutex;
std::filesystem::path universeRoot;
}

int StarSystem::find(std::string_view bodyId) const {
    for (std::size_t i = 0; i < bodies.size(); ++i)
        if (bodies[i].id == bodyId) return int(i);
    return -1;
}

StarSystem const* Universe::byDimension(std::string_view dimension) const {
    for (const auto& system : systems)
        if (system.dimension == dimension) return &system;
    return nullptr;
}

Universe loadUniverse(std::filesystem::path const& root) {
    Universe universe;
    std::vector<std::filesystem::path> folders;
    std::error_code error;
    for (auto it = std::filesystem::directory_iterator(root, error); !error && it != std::filesystem::directory_iterator(); it.increment(error))
        if (it->is_directory() && std::filesystem::exists(it->path() / (it->path().filename().string() + ".json"))) folders.push_back(it->path());
    if (folders.empty()) universe.problems.push_back("no star systems under " + root.generic_string());
    constexpr std::array<std::string_view, 4> order{"solar_system", "alpha_centauri", "b1400_centauri", "gaia_bh_1"};
    const auto rank = [&](std::filesystem::path const& p) {
        const auto it = std::find(order.begin(), order.end(), p.filename().string());
        return it == order.end() ? order.size() : std::size_t(it - order.begin());
    };
    std::sort(folders.begin(), folders.end(), [&](auto const& a, auto const& b) { return std::pair(rank(a), a) < std::pair(rank(b), b); });
    for (const auto& folder : folders) {
        const auto file = readJson(folder / (folder.filename().string() + ".json"), universe.problems);
        if (!file) continue;
        auto system = loadSystem(folder, *file, universe.problems);
        if (system.bodies.empty()) {
            universe.problems.push_back(system.id + ": no bodies");
            continue;
        }
        universe.systems.push_back(std::move(system));
    }
    return universe;
}

void setUniverseRoot(std::filesystem::path root) {
    std::scoped_lock lock(rootMutex);
    universeRoot = std::move(root);
}

Universe const& universe() {
    static const Universe loaded = [] {
        std::scoped_lock lock(rootMutex);
        return loadUniverse(universeRoot);
    }();
    return loaded;
}

glm::dmat3 modelRotation(glm::dvec3 degrees) {
    return about({0, 1, 0}, glm::radians(-degrees.y)) * about({1, 0, 0}, glm::radians(degrees.x)) *
           about({0, 0, 1}, glm::radians(-degrees.z));
}

glm::dvec3 bodyCenter(StarSystem const& system, std::size_t index, double ticks) {
    const auto& body = system.bodies[index];
    if (body.parent < 0) return body.center;
    const auto parent = std::size_t(body.parent);
    const glm::dvec3 parentNow = bodyCenter(system, parent, ticks);
    return parentNow + about({0, 1, 0}, turn(ticks, body.orbit)) * (body.center - system.bodies[parent].center);
}

glm::dmat3 bodyRotation(StarSystem const& system, std::size_t index, double ticks) {
    const auto& body = system.bodies[index];
    return modelRotation(body.rotation) * about({0, 1, 0}, turn(ticks, body.spin));
}

glm::dvec3 lightCenter(StarSystem const& system, std::size_t index, double ticks) {
    const int light = system.bodies[index].light;
    return light < 0 ? bodyCenter(system, index, ticks) : bodyCenter(system, std::size_t(light), ticks);
}
}
