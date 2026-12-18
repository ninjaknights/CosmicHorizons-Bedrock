#include "atmosphere/CubeAtmosphere.h"
#include "rendering/meshes/CubeFaces.h"
#include "rendering/meshes/SpaceMeshes.h"
#include "rendering/textures/AccretionDisc.h"
#include "rendering/textures/PlanetAtlas.h"
#include "rendering/textures/SurfaceDetail.h"
#include "universe/Universe.h"
#include "weather/Aurora.h"
#include "weather/Meteor.h"
#include "weather/Storm.h"
#include "weather/Tornado.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <map>
#include <string>
#include <tuple>
#include <vector>

using namespace cosmos;

#define CHECK(condition, ...)                                                    \
    do {                                                                         \
        if (!(condition)) {                                                      \
            std::printf("FAILED %s:%d %s: ", __FILE__, __LINE__, #condition);    \
            std::printf(__VA_ARGS__);                                            \
            std::printf("\n");                                                   \
            return 1;                                                            \
        }                                                                        \
    } while (0)

namespace {
const std::filesystem::path assets = COSMOS_ASSET_DIR;

std::array<std::uint8_t, 4> pixel(atlas::GeneratedAtlas const& art, int x, int y) {
    const auto i = (std::size_t(y) * atlas::width + x) * 4;
    return {art.pixels[i], art.pixels[i + 1], art.pixels[i + 2], art.pixels[i + 3]};
}

glm::dvec3 normal(SceneVertex const& a, SceneVertex const& b, SceneVertex const& c) {
    return glm::cross(glm::dvec3(b.position - a.position), glm::dvec3(c.position - a.position));
}

int frontFacing(std::vector<SceneVertex> const& v, std::size_t begin, std::size_t end, int& back) {
    int front = 0;
    back = 0;
    for (std::size_t i = begin; i < end; i += 3) (glm::dot(normal(v[i], v[i + 1], v[i + 2]), -glm::dvec3(v[i].position)) > 0 ? front : back)++;
    return front;
}

// Every face texel on a shared cube edge must match its neighbour on the other face.
bool seamless(atlas::GeneratedAtlas const& art, int row) {
    std::map<std::array<double, 3>, std::array<std::uint8_t, 4>> edges;
    const int last = atlas::cell - 1;
    for (int face = 0; face < 6; ++face)
        for (int t = 0; t < atlas::cell; ++t)
            for (auto [x, y] : {std::pair{0, t}, {last, t}, {t, 0}, {t, last}}) {
                const auto p = cubePoint(cubeFaces[face], x / double(last), y / double(last));
                const std::array<double, 3> key{std::round(p.x * 1e6), std::round(p.y * 1e6), std::round(p.z * 1e6)};
                const auto color = pixel(art, face * atlas::cell + x, row * atlas::cell + y);
                const auto [it, added] = edges.emplace(key, color);
                if (!added && it->second != color) return false;
            }
    return true;
}

// Where /planet puts the player for a planet: three edges out on its lit side.
glm::dvec3 arrival(StarSystem const& system, std::size_t i, double ticks) {
    const auto center = bodyCenter(system, i, ticks);
    auto out = lightCenter(system, i, ticks) - center;
    out.y = 0;
    out = glm::length(out) > 1e-6 ? glm::normalize(out) : glm::dvec3(0, 0, 1);
    return center + glm::normalize(out + glm::dvec3(0.3, 0.12, 0)) * system.bodies[i].edge * 3.0;
}

int checkFrame(StarSystem const& system, atlas::GeneratedAtlas const& art, glm::dvec3 camera, double ticks) {
    SpaceFrame frame;
    buildSpaceFrame(system, art, camera, ticks, frame);
    CHECK(frame.opaque.size() % 3 == 0 && frame.glow.size() % 3 == 0 && frame.haze.size() % 3 == 0, "triangle lists");
    for (const auto* list : {&frame.opaque, &frame.glow, &frame.haze})
        for (std::size_t i = 0; i < list->size(); ++i) {
            const auto& v = (*list)[i];
            const auto p = glm::abs(v.position);
            CHECK(std::max({p.x, p.y, p.z}) <= skyHalfEdge + 1e-3, "%s: vertex outside the backdrop (%f %f %f)", system.id.c_str(), p.x, p.y, p.z);
            CHECK(v.uv.x > 0 && v.uv.x < 1 && v.uv.y > 0 && v.uv.y < 1, "uv out of range");
            CHECK(std::isfinite(v.color.r) && v.color.a >= 0 && v.color.a <= 1, "color");
            if (list != &frame.opaque || i >= skyVertexCount)
                CHECK(glm::length(glm::dvec3(v.position)) <= sceneRadius + 1e-3, "%s: object beyond scene radius (%f)", system.id.c_str(),
                      glm::length(glm::dvec3(v.position)));
        }
    int back = 0;
    CHECK(frontFacing(frame.opaque, 0, skyVertexCount, back) == int(skyVertexCount / 3) && back == 0, "sky winding, %d back", back);
    CHECK(!frame.glow.empty(), "%s: no glow", system.id.c_str());
    for (std::size_t i = 0; i < frame.glow.size(); i += 3) {
        const auto n = normal(frame.glow[i], frame.glow[i + 1], frame.glow[i + 2]);
        if (glm::length(n) < 1e-12) continue;
        CHECK(glm::dot(n, -glm::dvec3(frame.glow[i].position)) > 0, "%s: glow triangle %zu faces away", system.id.c_str(), i / 3);
    }
    // Depth slots: in true distance order, each body's far side is in front of the next one's near side.
    const auto scales = objectScales(system, camera, ticks);
    std::vector<std::pair<double, std::size_t>> byDistance;
    for (std::size_t i = 0; i < system.bodies.size(); ++i) byDistance.push_back({glm::distance(bodyCenter(system, i, ticks), camera), i});
    std::sort(byDistance.begin(), byDistance.end());
    for (std::size_t k = 0; k + 1 < byDistance.size(); ++k) {
        const auto [d0, a] = byDistance[k];
        const auto [d1, b] = byDistance[k + 1];
        if (objectReach(system, b) >= d1 * 0.9 || objectReach(system, a) >= d0) continue; // Inside a body's bounds.
        CHECK((d0 + objectReach(system, a)) * scales[a] < (d1 - objectReach(system, b)) * scales[b], "%s: bodies %zu and %zu share depth",
              system.id.c_str(), a, b);
    }
    return 0;
}
}

int main(int argc, char** argv) {
    // ---- Universe data -------------------------------------------------------------------------
    const auto universe = loadUniverse(assets / "universe");
    for (const auto& problem : universe.problems) std::printf("note: %s\n", problem.c_str());
    CHECK(universe.systems.size() == 4, "%zu systems", universe.systems.size());
    const char* ids[] = {"solar_system", "alpha_centauri", "b1400_centauri", "gaia_bh_1"};
    const std::size_t counts[] = {13, 4, 3, 3};
    for (int s = 0; s < 4; ++s) {
        CHECK(universe.systems[s].id == ids[s], "system %d is %s", s, universe.systems[s].id.c_str());
        CHECK(universe.systems[s].bodies.size() == counts[s], "%s has %zu bodies", ids[s], universe.systems[s].bodies.size());
        CHECK(universe.systems[s].dimension == std::string("cosmos:") + ids[s], "dimension %s", universe.systems[s].dimension.c_str());
    }
    CHECK(universe.problems.size() == 1, "only Sin's parent is broken (%zu problems)", universe.problems.size());
    const auto& solar = universe.systems[0];
    const auto& alpha = universe.systems[1];
    const auto& b1400 = universe.systems[2];
    const auto& gaia = universe.systems[3];
    const auto body = [](StarSystem const& system, char const* id) -> Body const& { return system.bodies[std::size_t(system.find(id))]; };
    CHECK(body(solar, "sun").kind == BodyKind::Star && body(solar, "sun").edge == 8000, "sun");
    CHECK(body(solar, "earth").center == glm::dvec3(-13750, systemLift, 73500) && body(solar, "earth").edge == 915, "earth from data");
    CHECK(body(solar, "earth").clouds && body(solar, "venus").clouds && !body(solar, "mars").clouds, "clouds");
    CHECK(!body(solar, "earth").night.empty() && body(solar, "earth").atmosphere, "earth layers");
    CHECK(body(solar, "saturn").rings.size() == 1 && body(solar, "saturn").rings[0].inner == 2350 && body(solar, "saturn").rings[0].outer == 4600,
          "saturn ring half-widths");
    CHECK(body(solar, "moon").parent == solar.find("earth") && body(solar, "moon").light == solar.find("sun"), "moon orbits earth");
    CHECK(body(alpha, "boreas").light == alpha.find("proxima"), "boreas is lit by proxima");
    CHECK(body(b1400, "sin").parent == b1400.find("j1407b") && body(b1400, "sin").light == b1400.find("j1407"), "sin orbits j1407b");
    CHECK(body(b1400, "j1407b").rings.size() == 8 && body(b1400, "j1407b").rings[7].particles, "j1407b rings");
    CHECK(body(gaia, "gaia").kind == BodyKind::BlackHole && body(gaia, "gaia").accretion && body(gaia, "gaia").temperature == 30000, "gaia");
    CHECK(body(gaia, "erebus").light == gaia.find("vega") && !body(gaia, "erebus").night.empty(), "erebus");
    CHECK(alpha.sky.custom && alpha.sky.seed == 7 && !solar.sky.custom && solar.sky.orientation == glm::dvec3(0, 135, -23), "skyboxes");

    // As loaded everything stands still, as in Cosmic Horizons: ships rely on it.
    for (const auto& system : universe.systems)
        for (std::size_t i = 0; i < system.bodies.size(); ++i)
            CHECK(bodyCenter(system, i, 1e7) == system.bodies[i].center && bodyRotation(system, i, 1e7) == bodyRotation(system, i, 0), "%s moves",
                  system.bodies[i].id.c_str());
    // Given periods, orbits keep each body's distance from its parent and close after one; stars stay.
    auto moving = universe.systems;
    for (auto& system : moving)
        for (auto& b : system.bodies)
            if (b.parent >= 0) b.orbit = 48000;
    for (const auto& system : moving)
        for (std::size_t i = 0; i < system.bodies.size(); ++i) {
            const auto& b = system.bodies[i];
            CHECK(glm::distance(bodyCenter(system, i, 0), b.center) < 1e-6, "tick 0 is the data position");
            if (b.parent < 0) {
                CHECK(b.kind != BodyKind::Planet || system.id == "none", "%s has no parent", b.id.c_str());
                CHECK(glm::distance(bodyCenter(system, i, 1e7), b.center) < 1e-6, "%s moves without a parent", b.id.c_str());
                continue;
            }
            const auto parentAt = [&](double t) { return bodyCenter(system, std::size_t(b.parent), t); };
            const double start = glm::distance(b.center, parentAt(0));
            for (const double t : {b.orbit * 0.37, 1e7})
                CHECK(std::abs(glm::distance(bodyCenter(system, i, t), parentAt(t)) - start) < 1e-6 * start, "%s orbit radius drifts", b.id.c_str());
            CHECK(glm::distance(bodyCenter(system, i, b.orbit), parentAt(b.orbit)) - start < 1e-6 * start, "%s orbit", b.id.c_str());
            CHECK(glm::distance(bodyCenter(system, i, b.orbit * 0.25), b.center) > 0.1 * start, "%s does not move", b.id.c_str());
        }

    // ---- Atlases -------------------------------------------------------------------------------
    std::vector<atlas::GeneratedAtlas> arts;
    for (const auto& system : universe.systems) {
        const auto started = std::chrono::steady_clock::now();
        arts.push_back(atlas::generate(system, assets / "textures"));
        const auto& art = arts.back();
        std::printf("%s atlas: %dx%d in %.1fs\n", system.id.c_str(), atlas::width, art.layout.height(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
        for (const auto& file : art.missing) CHECK(false, "%s: texture %s missing", system.id.c_str(), file.c_str());
        CHECK(art.pixels.size() == std::size_t(atlas::width) * art.layout.height() * 4, "size %zu", art.pixels.size());
        for (std::size_t i = 0; i < system.bodies.size(); ++i)
            for (const int row : {art.layout.surface[i], art.layout.night[i], art.layout.clouds[i]})
                if (row >= 0) CHECK(seamless(art, row), "%s/%s row %d seam mismatch", system.id.c_str(), system.bodies[i].id.c_str(), row);
        // Skybox: dark sky with a bright galaxy band and scattered stars, seamless across faces.
        std::map<std::array<double, 3>, std::array<std::uint8_t, 4>> edges;
        int dark = 0, bright = 0, total = 0, mismatched = 0;
        const int last = atlas::skyFace - 1;
        for (int face = 0; face < 6; ++face)
            for (int y = 0; y < atlas::skyFace; ++y)
                for (int x = 0; x < atlas::skyFace; ++x) {
                    const auto p = pixel(art, atlas::skyFaceX(face) + x, atlas::skyFaceY(art.layout, face) + y);
                    const int sum = p[0] + p[1] + p[2];
                    dark += sum < 30, bright += sum > 240, ++total;
                    if (x == 0 || y == 0 || x == last || y == last) {
                        const auto q = cubePoint(cubeFaces[face], x / double(last), y / double(last));
                        const auto [it, added] = edges.emplace(std::array<double, 3>{std::round(q.x * 1e6), std::round(q.y * 1e6), std::round(q.z * 1e6)}, p);
                        mismatched += !added && it->second != p;
                    }
                }
        CHECK(mismatched == 0, "%s: %d sky seam texels differ", system.id.c_str(), mismatched);
        CHECK(dark > total / 3 && bright > 1000 && bright < total / 4, "%s sky has %d dark and %d bright of %d texels", system.id.c_str(), dark, bright, total);
    }
    // Different seeds give different skies.
    CHECK(pixel(arts[0], 100, arts[0].layout.skyRow * atlas::cell + 100) != pixel(arts[1], 100, arts[1].layout.skyRow * atlas::cell + 100) ||
              pixel(arts[0], 300, arts[0].layout.skyRow * atlas::cell + 200) != pixel(arts[1], 300, arts[1].layout.skyRow * atlas::cell + 200),
          "skies identical");
    {
        // Saturn's ring strip: transparent inner edge, dense B ring around 60% of the way out.
        const auto& profile = arts[0].rings[std::size_t(solar.find("saturn"))][0];
        CHECK(profile.at(0).a < 0.06 && profile.at(0.6).a > 0.78, "ring profile %f %f", profile.at(0).a, profile.at(0.6).a);
        // Earth's clouds cover part of the planet.
        const int row = arts[0].layout.clouds[std::size_t(solar.find("earth"))];
        int covered = 0;
        for (int y = 0; y < atlas::cell; ++y)
            for (int x = 0; x < 6 * atlas::cell; ++x) covered += pixel(arts[0], x, row * atlas::cell + y)[3] > 0;
        const double share = covered / (6.0 * atlas::cell * atlas::cell);
        CHECK(share > 0.1 && share < 0.9, "earth cloud cover %f", share);
        // Gaia's disc: dark inside the horizon, bright bands around it, dark beyond.
        const auto cell = arts[3].layout.disc[std::size_t(gaia.find("gaia"))];
        CHECK(cell.valid(), "disc cell");
        const auto at = [&](double u, double v) { return pixel(arts[3], cell.column * atlas::cell + int(u * 255), cell.row * atlas::cell + int(v * 255)); };
        int lit = 0;
        for (int k = 0; k < 64; ++k) {
            const auto p = at(0.5 + 0.3 * std::cos(k * 0.1), 0.5 + 0.3 * std::sin(k * 0.1));
            lit += p[0] + p[1] + p[2] > 120;
        }
        CHECK(at(0.5, 0.5)[0] == 0 && lit > 16, "disc pattern (%d lit)", lit);
        // Hot stars burn blue-white, cool ones orange.
        const auto& vega = arts[3].stars[std::size_t(gaia.find("vega"))];
        const auto& proxima = arts[1].stars[std::size_t(alpha.find("proxima"))];
        CHECK(vega.rim.b > vega.rim.r * 0.9 && proxima.rim.b < proxima.rim.r * 0.5, "star colours");
    }
    if (argc > 1) {
        // `space-test <prefix>` writes each atlas as <prefix><system>.pam for viewing.
        for (const auto& art : arts) {
            if (FILE* out = std::fopen((std::string(argv[1]) + art.system + ".pam").c_str(), "wb")) {
                std::fprintf(out, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", atlas::width, art.layout.height());
                std::fwrite(art.pixels.data(), 1, art.pixels.size(), out);
                std::fclose(out);
            }
        }
    }

    // ---- Scenes --------------------------------------------------------------------------------
    for (std::size_t s = 0; s < universe.systems.size(); ++s) {
        const auto& system = universe.systems[s];
        for (const double ticks : {0.0, 3.21e6}) {
            std::vector<glm::dvec3> cameras{glm::dvec3(-2e6, 5e5, 9e6)};
            for (std::size_t i = 0; i < system.bodies.size(); ++i) {
                const auto center = bodyCenter(system, i, ticks);
                cameras.push_back(system.bodies[i].kind == BodyKind::Planet ? arrival(system, i, ticks)
                                                                           : center + glm::dvec3(0.2, 0.3, 1) * system.bodies[i].edge * 1.5);
                if (system.bodies[i].atmosphere) cameras.push_back(center + glm::dvec3(0, 0, -system.bodies[i].edge * 0.58));
                for (const auto& ring : system.bodies[i].rings) // In the ring's dust layer.
                    cameras.push_back(center + modelRotation(ring.rotation) * glm::dvec3((ring.inner + ring.outer) / 2, 5, 0));
            }
            for (const auto& camera : cameras)
                if (const int failed = checkFrame(system, arts[s], camera, ticks)) return failed;
        }
    }

    // Opaque layout from far away: sky, then each body (stars 4x4 per face, planets 8x8, horizons 2x2).
    for (std::size_t s = 0; s < universe.systems.size(); ++s) {
        const auto& system = universe.systems[s];
        SpaceFrame frame;
        buildSpaceFrame(system, arts[s], glm::dvec3(-2e6, 5e5, 9e6), 0, frame);
        std::size_t at = skyVertexCount;
        for (const auto& b : system.bodies) {
            const std::size_t count = 6 * 6 * (b.kind == BodyKind::Star ? 16 : b.kind == BodyKind::BlackHole ? 4 : 64);
            int back = 0;
            const int front = frontFacing(frame.opaque, at, at + count, back);
            CHECK(front > 0 && back > 0 && front <= back, "%s winding %d/%d", b.id.c_str(), front, back);
            at += count;
        }
        CHECK(at == frame.opaque.size(), "%s opaque layout %zu != %zu", system.id.c_str(), at, frame.opaque.size());
    }

    // Earth from its arrival point: lit side bright, night side dark, city lights and clouds present.
    {
        const auto earth = std::size_t(solar.find("earth"));
        SpaceFrame frame;
        buildSpaceFrame(solar, arts[0], arrival(solar, earth, 0), 0, frame);
        std::size_t at = skyVertexCount;
        for (std::size_t i = 0; i < earth; ++i) at += 6 * 6 * (solar.bodies[i].kind == BodyKind::Star ? 16 : 64);
        float darkest = 1, brightest = 0;
        for (std::size_t i = at; i < at + 6 * 6 * 64; ++i) darkest = std::min(darkest, frame.opaque[i].color.g), brightest = std::max(brightest, frame.opaque[i].color.g);
        CHECK(darkest < 0.1f && brightest > 0.6f, "earth lighting %f..%f", darkest, brightest);
        CHECK(frame.haze.size() > 1000, "earth haze %zu", frame.haze.size());
    }

    // Saturn's shadow falls across its ring, and its dust shows near the ring plane.
    {
        const auto saturn = std::size_t(solar.find("saturn"));
        const auto& ring = solar.bodies[saturn].rings[0];
        const auto center = bodyCenter(solar, saturn, 0);
        const auto frame0 = modelRotation(ring.rotation);
        SpaceFrame far, near;
        buildSpaceFrame(solar, arts[0], center + glm::dvec3(0, 12000, 3000), 0, far);
        buildSpaceFrame(solar, arts[0], center + frame0 * glm::dvec3(3500, 3, 0), 0, near);
        int shadowed = 0, sunny = 0;
        for (const auto& v : far.haze) shadowed += v.color.r < 0.05f, sunny += v.color.r > 0.3f;
        CHECK(shadowed > 30 && sunny > 1000, "ring shadow: %d shadowed, %d sunny", shadowed, sunny);
        CHECK(near.opaque.size() > far.opaque.size() + 18 * 200, "ring dust: %zu vs %zu opaque vertices", near.opaque.size(), far.opaque.size());
    }

    // Ring dust and the layers our own shader draws, as the game's camera sees them.
    for (const auto& [system, id, artIndex] : {std::tuple{&solar, "saturn", 0}, {&solar, "uranus", 0}, {&solar, "neptune", 0}, {&universe.systems[2], "j1407b", 2}, {&gaia, "erebus", 3}}) {
        const auto index = std::size_t(system->find(id));
        const auto& planet = system->bodies[index];
        const auto center = bodyCenter(*system, index, 5000);
        for (const double height : {6.0, 60.0, 400.0}) {
            const auto& ring = planet.rings[planet.rings.size() / 2];
            const auto turn = modelRotation(ring.rotation);
            const auto camera = center + turn * glm::dvec3(glm::mix(ring.inner, ring.outer, 0.6), height, 30);
            CameraView view{glm::lookAt(glm::dvec3(0), turn * glm::normalize(glm::dvec3(-0.2, -0.1, 1)), glm::dvec3(0, 1, 0)),
                            glm::perspective(glm::radians(70.0), 16.0 / 9, 0.05, 1000.0), false, true, {}};
            for (std::size_t b = 0; b < system->bodies.size(); ++b)
                if (system->bodies[b].clouds) view.shaderClouds.push_back(b);
            SpaceFrame frame, again;
            double ms = 1e9;
            for (int k = 0; k < 5; ++k) {
                const auto started = std::chrono::steady_clock::now();
                buildSpaceFrame(*system, arts[std::size_t(artIndex)], camera, 5000, frame, &view);
                ms = std::min(ms, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
            }
            buildSpaceFrame(*system, arts[std::size_t(artIndex)], camera, 5000, again, &view);
            std::printf("%s ring, %3.0f blocks up: %.2f ms, %zu particles, %zu opaque vertices\n", id, height, ms, frame.dust, frame.opaque.size());
            CHECK(height > 100 || frame.dust > 300, "%s ring has %zu particles", id, frame.dust);
            CHECK(frame.dust == again.dust && frame.opaque.back().position == again.opaque.back().position, "%s dust differs between equal frames", id);
            std::size_t sheets = 0, clouds = 0, before = 0;
            for (const auto& layer : frame.layers) {
                CHECK(layer.after >= before && layer.after <= frame.haze.size(), "%s layer order", id);
                before = layer.after;
                (layer.kind == SpaceFrame::ShaderLayer::Ring ? sheets : clouds) += 1;
                CHECK(!layer.vertices.empty() && layer.vertices.size() % 3 == 0, "%s layer mesh", id);
                for (const auto& v : layer.vertices) CHECK(glm::length(v.position) <= sceneRadius * 1.01, "%s layer outside the scene", id);
            }
            std::size_t ringsWanted = 0;
            for (const auto& b : system->bodies) ringsWanted += b.rings.size();
            CHECK(sheets > 0 && sheets <= ringsWanted && clouds == view.shaderClouds.size(), "%s: %zu sheets and %zu clouds", id, sheets, clouds);
        }
    }

    // An eclipse: a moon between a star and a planet darkens the planet's day side.
    {
        StarSystem test{"test", "Test", "cosmos:test", {}, {}};
        Body star;
        star.id = "star", star.kind = BodyKind::Star, star.center = {0, systemLift, 0}, star.edge = 1000;
        Body planet;
        planet.id = "planet", planet.center = {0, systemLift, 20000}, planet.edge = 1000, planet.light = 0;
        Body moon = planet;
        moon.id = "moon", moon.center = {0, systemLift, 10000}, moon.edge = 700;
        test.bodies = {star, planet};
        const auto plain = atlas::generate(test);
        SpaceFrame lit, eclipsed;
        const glm::dvec3 camera{0, systemLift + 300, 17000};
        buildSpaceFrame(test, plain, camera, 0, lit);
        test.bodies.push_back(moon);
        const auto withMoon = atlas::generate(test);
        buildSpaceFrame(test, withMoon, camera, 0, eclipsed);
        const std::size_t at = skyVertexCount + 6 * 6 * 16;
        float brightest = 0, brightestEclipsed = 0;
        for (std::size_t i = at; i < at + 6 * 6 * 64; ++i) brightest = std::max(brightest, lit.opaque[i].color.g), brightestEclipsed = std::max(brightestEclipsed, eclipsed.opaque[i].color.g);
        CHECK(brightest > 0.9f && brightestEclipsed < 0.5f, "eclipse: %f lit, %f eclipsed", brightest, brightestEclipsed);
    }

    // Lens flare: looking at the sun adds flare quads flareDistance in front of the camera.
    {
        const auto earth = std::size_t(solar.find("earth"));
        const auto camera = arrival(solar, earth, 0) + glm::dvec3(0, 3000, 0);
        const auto sun = bodyCenter(solar, std::size_t(solar.find("sun")), 0);
        const glm::dvec3 ahead = glm::normalize(glm::normalize(sun - camera) + glm::dvec3(0.05, 0.02, 0));
        CameraView view{glm::lookAt(glm::dvec3(0), ahead, glm::dvec3(0, 1, 0)), glm::perspective(glm::radians(70.0), 16.0 / 9, 0.05, 1000.0)};
        SpaceFrame plain, flared;
        buildSpaceFrame(solar, arts[0], camera, 0, plain);
        buildSpaceFrame(solar, arts[0], camera, 0, flared, &view);
        CHECK(flared.glow.size() > plain.glow.size() + 1000, "flare adds %zu vertices", flared.glow.size() - plain.glow.size());
        for (std::size_t i = plain.glow.size(); i < flared.glow.size(); ++i)
            CHECK(std::abs(glm::length(glm::dvec3(flared.glow[i].position)) - flareDistance) < 1e-3, "flare vertex off its sphere");
        // Facing away: no flare.
        CameraView away{glm::lookAt(glm::dvec3(0), -ahead, glm::dvec3(0, 1, 0)), view.projection};
        SpaceFrame behind;
        buildSpaceFrame(solar, arts[0], camera, 0, behind, &away);
        CHECK(behind.glow.size() == plain.glow.size(), "flare behind the camera");
    }

    // Black hole: ray traced from where /planet gaia lands, and from a few other spots.
    {
        const auto index = std::size_t(gaia.find("gaia"));
        const auto center = bodyCenter(gaia, index, 0);
        const auto projection = glm::perspective(glm::radians(70.0), 16.0 / 9, 0.05, 1000.0);
        const auto viewFrom = [&](glm::dvec3 camera) {
            return CameraView{glm::lookAt(glm::dvec3(0), glm::normalize(center - camera), glm::dvec3(0, 1, 0)), projection};
        };
        const auto tilt = bodyRotation(gaia, index, 0);
        const std::pair<char const*, glm::dvec3> spots[] = {{"arrival", arrival(gaia, index, 0)},
                                                             {"edge_on", center + tilt * glm::dvec3(0, 900, 30000)},
                                                             {"above", center + tilt * glm::dvec3(0, 26000, 9000)},
                                                             {"far", center + tilt * glm::dvec3(20000, 12000, 90000)},
                                                             {"screenshot", glm::dvec3(75942, 24034.6, 23539)}}; // A spot from an in-game report.
        for (const auto& [name, camera] : spots) {
            const auto view = viewFrom(camera);
            SpaceFrame frame;
            buildSpaceFrame(gaia, arts[3], camera, 1000, frame, &view);
            CHECK(frame.holeRequest.has_value(), "%s: black hole requested", name);
            if (!frame.holeRequest) continue;
            // From outside its cube's reach, the image does not depend on where the player looks.
            if (glm::distance(camera, center) > gaia.bodies[index].edge * 1.1) {
                auto turned = *frame.holeRequest;
                turned.viewProjection = projection * glm::lookAt(glm::dvec3(0), glm::normalize(center - camera + glm::dvec3(9000, 4000, -2000)), glm::dvec3(0, 1, 0));
                const auto a = hole::trace(*frame.holeRequest), b = hole::trace(turned);
                CHECK(a.visible && a.pixels == b.pixels && a.corners == b.corners, "%s: image changed with the view direction", name);
            }
            hole::Image image;
            double ms = 1e9; // Best of five: this machine's timings are noisy.
            for (int k = 0; k < 5; ++k) {
                const auto started = std::chrono::steady_clock::now();
                image = hole::trace(*frame.holeRequest);
                ms = std::min(ms, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
            }
            const auto shown = holeQuad(image, frame.holeDepth);
            CHECK(image.visible && shown.size() == 6, "%s: black hole image", name);
            if (!image.visible) continue;
            const auto& px = image.pixels;
            int opaque = 0, clear = 0, bright = 0;
            for (std::size_t i = 0; i < px.size(); i += 4) {
                opaque += px[i + 3] == 255, clear += px[i + 3] == 0;
                bright += px[i + 3] == 255 && px[i] + px[i + 1] + px[i + 2] > 300;
            }
            // The hole's center sits in the middle of the screen: the shadow is black there.
            // Where the ray to the hole's center crosses the image plane, in texels.
            const auto toCenter = glm::normalize(center - camera);
            const auto planeHit = toCenter / glm::dot(toCenter, image.forward);
            const auto corner = [&](std::size_t k) { return image.corners[k] / glm::dot(image.corners[k], image.forward); };
            const auto across = corner(1) - corner(0), down = corner(3) - corner(0);
            const auto offset = planeHit - corner(0);
            const int cx = int(glm::dot(offset, across) / glm::dot(across, across) * hole::imageWidth);
            const int cy = int(glm::dot(offset, down) / glm::dot(down, down) * hole::imageHeight);
            CHECK(cx >= 0 && cx < hole::imageWidth && cy >= 0 && cy < hole::imageHeight, "%s: center on the image", name);
            const auto* c = &px[(std::size_t(std::clamp(cy, 0, hole::imageHeight - 1)) * hole::imageWidth + std::size_t(std::clamp(cx, 0, hole::imageWidth - 1))) * 4];
            std::printf("black hole %s: %.2f ms, %d opaque, %d clear, %d bright, center %d %d %d %d\n", name, ms, opaque, clear, bright, c[0], c[1], c[2], c[3]);
            // Edge on, the near side of the disc crosses the middle.
            if (std::string(name) != "edge_on") CHECK(c[3] == 255 && c[0] + c[1] + c[2] < 30, "%s: black shadow at the center", name);
            CHECK(bright > 200, "%s: disc visible (%d bright texels)", name, bright);
            for (const auto& v : shown) CHECK(glm::dot(glm::dvec3(v.position), glm::normalize(center - camera)) > 0, "%s: quad in front", name);
            // With a prefix, the image blended over the sky it would cover in game.
            if (argc > 1)
                if (FILE* out = std::fopen((std::string(argv[1]) + "black_hole_" + name + ".pam").c_str(), "wb")) {
                    std::vector<std::uint8_t> shown(px.size());
                    for (int y = 0; y < hole::imageHeight; ++y)
                        for (int x = 0; x < hole::imageWidth; ++x) {
                            const double u = (x + 0.5) / hole::imageWidth, v = (y + 0.5) / hole::imageHeight;
                            const auto direction = glm::normalize(glm::mix(glm::mix(corner(0), corner(1), u), glm::mix(corner(3), corner(2), u), v));
                            const auto sky = hole::skyColor(arts[3], direction);
                            const auto at = (std::size_t(y) * hole::imageWidth + std::size_t(x)) * 4;
                            const double a = px[at + 3] / 255.0;
                            for (int i = 0; i < 3; ++i) shown[at + i] = std::uint8_t(std::lround(std::clamp(px[at + i] / 255.0 * a + sky[i] * (1 - a), 0.0, 1.0) * 255));
                            shown[at + 3] = 255;
                        }
                    std::fprintf(out, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", hole::imageWidth, hole::imageHeight);
                    std::fwrite(shown.data(), 1, shown.size(), out);
                    std::fclose(out);
                }
        }
    }

    // Close-up surfaces (SurfaceDetail): full-resolution maps lit per texel.
    {
        using Bytes = std::vector<std::uint8_t>;
        const auto timed = [](auto&& work, double& ms) {
            const auto started = std::chrono::steady_clock::now();
            auto result = work();
            ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
            return result;
        };
        const auto texel = [](Bytes const& px, int face, int x, int y) {
            const auto at = ((std::size_t(face / 3 * detail::faceSize + y)) * detail::width + std::size_t(face % 3 * detail::faceSize + x)) * 4;
            return std::array<int, 4>{px[at], px[at + 1], px[at + 2], px[at + 3]};
        };
        const auto luma = [](std::array<int, 4> c) { return c[0] + c[1] + c[2]; };
        const auto dump = [&](Bytes const& px, std::string const& name) {
            if (argc < 2) return;
            if (FILE* out = std::fopen((std::string(argv[1]) + "surface_" + name + ".pam").c_str(), "wb")) {
                std::fprintf(out, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", detail::width, detail::height);
                std::fwrite(px.data(), 1, px.size(), out);
                std::fclose(out);
            }
        };
        // Texels on a shared cube edge agree with the neighbouring face.
        const auto seamGap = [&](Bytes const& px) {
            std::map<std::array<double, 3>, std::array<int, 4>> edges;
            int worst = 0;
            const int last = detail::faceSize - 1;
            for (int face = 0; face < 6; ++face)
                for (int t = 0; t < detail::faceSize; ++t)
                    for (auto [x, y] : {std::pair{0, t}, {last, t}, {t, 0}, {t, last}}) {
                        const auto q = cubePoint(cubeFaces[std::size_t(face)], x / double(last), y / double(last));
                        const std::array<double, 3> key{std::round(q.x * 1e6), std::round(q.y * 1e6), std::round(q.z * 1e6)};
                        const auto color = texel(px, face, x, y);
                        const auto [it, added] = edges.emplace(key, color);
                        if (!added)
                            for (int k = 0; k < 3; ++k) worst = std::max(worst, std::abs(it->second[k] - color[k]));
                    }
            return worst;
        };
        const auto load = [&](StarSystem const& system, char const* id, std::vector<std::string>* missing = nullptr) {
            double ms = 0;
            auto maps = timed([&] { return detail::load(body(system, id), assets / "textures", missing); }, ms);
            std::printf("%s surface maps: %.0f ms\n", id, ms);
            return maps;
        };

        // Earth: albedo and night map; its listed normal and specular maps do not exist.
        std::vector<std::string> missing;
        const auto earth = load(solar, "earth", &missing);
        CHECK(earth && !detail::flows(*earth) && !detail::glossy(*earth), "earth maps");
        CHECK(missing.size() == 2, "earth's absent normal and specular maps listed (%zu)", missing.size());
        detail::Request request;
        request.maps = earth;
        request.light = {1, 0, 0};
        request.camera = {0, 0, 4};
        double ms = 0;
        const auto earthLit = timed([&] { return detail::shade(request); }, ms);
        std::printf("earth surface shade: %.1f ms for six faces\n", ms);
        CHECK(earthLit->size() == detail::byteCount, "earth texture size");
        CHECK(seamGap(*earthLit) <= 2, "earth seams differ by %d", seamGap(*earthLit));
        // +X faces the light; -X is in darkness, where only the city lights show.
        int day = 0, cities = 0, dark = 0;
        for (int y = 0; y < detail::faceSize; y += 4)
            for (int x = 0; x < detail::faceSize; x += 4) {
                day += luma(texel(*earthLit, 0, x, y)) > 150;
                const int night = luma(texel(*earthLit, 1, x, y));
                cities += night > 60, dark += night < 30;
            }
        std::printf("earth: %d day, %d city and %d dark texels of 16384\n", day, cities, dark);
        CHECK(day > 8000 && cities > 30 && dark > 8000, "earth day and night sides");
        dump(*earthLit, "earth");

        // Boreas: the normal map roughens the shading, the specular map adds a moving highlight.
        const auto boreas = load(alpha, "boreas");
        CHECK(boreas && detail::glossy(*boreas) && !detail::flows(*boreas), "boreas maps");
        Body smooth = body(alpha, "boreas");
        smooth.normal.clear(), smooth.specular.clear();
        const auto boreasSmooth = detail::load(smooth, assets / "textures");
        request.maps = boreas;
        request.light = glm::normalize(glm::dvec3(1, 0.3, 0.2));
        request.camera = request.light * 4.0; // The highlight sits where the light is reflected straight back.
        const auto boreasGlint = detail::shade(request);
        request.camera = glm::dvec3(0, 0, 4);
        const auto boreasSide = detail::shade(request);
        request.maps = boreasSmooth;
        const auto boreasFlat = detail::shade(request);
        int bumped = 0, glint = 0;
        for (int y = 0; y < detail::faceSize; ++y)
            for (int x = 0; x < detail::faceSize; ++x) {
                bumped += std::abs(luma(texel(*boreasSide, 0, x, y)) - luma(texel(*boreasFlat, 0, x, y))) > 12;
                glint += luma(texel(*boreasGlint, 0, x, y)) > luma(texel(*boreasSide, 0, x, y)) + 30;
            }
        std::printf("boreas: %d bumped texels, %d brighter in the glint, of %d\n", bumped, glint, detail::faceSize * detail::faceSize);
        CHECK(bumped > 10000, "boreas normal map shows (%d)", bumped);
        CHECK(glint > 1000, "boreas specular highlight (%d)", glint);
        CHECK(seamGap(*boreasFlat) <= 2, "boreas seams differ by %d", seamGap(*boreasFlat));
        dump(*boreasGlint, "boreas");

        // Jupiter: the bands flow; a partial refresh keeps the faces it leaves out.
        const auto jupiter = load(solar, "jupiter");
        CHECK(jupiter && detail::flows(*jupiter) && !detail::glossy(*jupiter), "jupiter maps");
        request = {};
        request.maps = jupiter;
        request.light = {0, 0, 1};
        const auto bands0 = detail::shade(request);
        request.ticks = 60;
        request.camera = {1.5, 0.2, 4};
        request.faces = detail::visibleFaces(request.camera);
        request.previous = bands0;
        const auto bands1 = timed([&] { return detail::shade(request); }, ms);
        std::printf("jupiter flow refresh: %.1f ms for %d faces\n", ms, int(std::count(request.faces.begin(), request.faces.end(), true)));
        CHECK(request.faces[4] && !request.faces[5] && request.faces[0] && !request.faces[1], "visible faces from +Z");
        int moved = 0, kept = 0;
        for (int y = 0; y < detail::faceSize; y += 2)
            for (int x = 0; x < detail::faceSize; x += 2) {
                moved += texel(*bands0, 4, x, y) != texel(*bands1, 4, x, y);
                kept += texel(*bands0, 5, x, y) == texel(*bands1, 5, x, y);
            }
        std::printf("jupiter: %d flowed and %d kept texels of 65536\n", moved, kept);
        CHECK(moved > 3000, "jupiter bands flow (%d)", moved);
        CHECK(kept == 65536, "jupiter hidden face kept (%d)", kept);
        dump(*bands1, "jupiter");

        // Venus glows on its own (emissive); Erebus has normal, specular and night maps.
        const auto venus = load(solar, "venus");
        request = {};
        request.maps = venus;
        request.light = {1, 0, 0};
        const auto venusLit = detail::shade(request);
        int glowing = 0;
        for (int y = 0; y < detail::faceSize; y += 4)
            for (int x = 0; x < detail::faceSize; x += 4) glowing += luma(texel(*venusLit, 1, x, y)) > 40;
        std::printf("venus: %d glowing night texels of 16384\n", glowing);
        dump(*venusLit, "venus");
        const auto erebus = load(gaia, "erebus");
        CHECK(erebus && detail::glossy(*erebus), "erebus maps");

        // In the scene: Earth seen from where /planet earth lands gets a detail mesh instead of its atlas surface.
        const auto earthIndex = std::size_t(solar.find("earth"));
        const auto camera = arrival(solar, earthIndex, 0);
        SpaceFrame plain, detailed;
        buildSpaceFrame(solar, arts[0], camera, 0, plain);
        const std::vector<std::size_t> chosen{earthIndex};
        buildSpaceFrame(solar, arts[0], camera, 0, detailed, nullptr, &chosen);
        const auto candidate = std::find_if(plain.detailCandidates.begin(), plain.detailCandidates.end(), [&](auto const& c) { return c.body == earthIndex; });
        CHECK(candidate != plain.detailCandidates.end() && candidate->apparent > detailStart, "earth is a detail candidate");
        CHECK(std::abs(glm::length(candidate->camera) * body(solar, "earth").edge / 2 - glm::distance(camera, bodyCenter(solar, earthIndex, 0))) < 1e-6 *
                  glm::distance(camera, bodyCenter(solar, earthIndex, 0)), "candidate camera in half-edges");
        CHECK(plain.details.empty() && detailed.details.size() == 1 && detailed.details[0].body == earthIndex, "earth detail mesh");
        CHECK(detailed.details[0].vertices.size() == 6 * 8 * 8 * 6, "detail mesh size %zu", detailed.details[0].vertices.size());
        CHECK(detailed.opaque.size() + 6 * 8 * 8 * 6 == plain.opaque.size(), "atlas surface replaced (%zu vs %zu)", detailed.opaque.size(), plain.opaque.size());
        CHECK(detailed.glow.size() < plain.glow.size(), "city light shell dropped");
        int back = 0;
        const auto& mesh = detailed.details[0].vertices;
        const int front = frontFacing(mesh, 0, mesh.size(), back);
        CHECK(front > 0 && back > 0, "detail mesh is a closed cube (%d front, %d back)", front, back);
        for (const auto& v : mesh) CHECK(v.uv.x > 0 && v.uv.x < 1 && v.uv.y > 0 && v.uv.y < 1 && v.color.r > 0 && v.color.r <= 1.0001f, "detail vertex");
    }

    // Cube atmosphere physics, in shell units (outer half-size 0.5), camera in front of the -Z face.
    {
        const Atmosphere earth{{700, 530, 440}, 0.2, 3.5, 20};
        const double inner = 0.5 / 1.2;
        const glm::dvec3 eye(0, 0, -3), toSun(0, 0, -1);
        const auto down = scatterThroughShell(eye, {0, 0, 1}, inner, toSun, earth);
        const auto limb = scatterThroughShell(eye, glm::normalize(glm::dvec3(0.42, 0, 2.5)), inner, toSun, earth);
        const auto night = scatterThroughShell(eye, {0, 0, 1}, inner, -toSun, earth);
        const auto miss = scatterThroughShell(eye, {1, 0, 0}, inner, toSun, earth);
        CHECK(down.alpha > 0.05f && limb.alpha > down.alpha, "limb %f should exceed face haze %f", limb.alpha, down.alpha);
        CHECK(down.color.b == 1.0f && down.color.r < 0.8f, "earth haze not blue (%f %f %f)", down.color.r, down.color.g, down.color.b);
        CHECK(night.alpha < 1e-4f && miss.alpha == 0, "night %f / miss %f", night.alpha, miss.alpha);
    }
    // Frame cost at the busiest spots: inside Saturn's dust, beside J1407b's eight rings, at Gaia.
    for (const auto& [system, art, camera] : {std::tuple{&solar, &arts[0], bodyCenter(solar, std::size_t(solar.find("saturn")), 0) +
                                                                                modelRotation(body(solar, "saturn").rings[0].rotation) * glm::dvec3(3500, 3, 0)},
                                              std::tuple{&b1400, &arts[2], arrival(b1400, std::size_t(b1400.find("j1407b")), 0)},
                                              std::tuple{&gaia, &arts[3], bodyCenter(gaia, std::size_t(gaia.find("gaia")), 0) + glm::dvec3(0, 9000, 24000)}}) {
        SpaceFrame frame;
        const auto started = std::chrono::steady_clock::now();
        for (int k = 0; k < 20; ++k) buildSpaceFrame(*system, *art, camera, k * 7.0, frame);
        std::printf("%s frame: %.2f ms, %zu opaque, %zu glow, %zu haze vertices\n", system->id.c_str(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / 20, frame.opaque.size(),
                    frame.glow.size(), frame.haze.size());
    }
    // Planet skies: the Moon sees Earth, the Sun and Mars on a black sky; Mars fades its skybox by day.
    {
        const auto& moon = body(solar, "moon");
        const auto& mars = body(solar, "mars");
        CHECK(moon.sky && moon.sky->bodies.size() == 3 && moon.sky->bodies[0].object == "earth" && moon.sky->bodies[0].phases == 32 &&
                  !moon.sky->air && moon.sky->fade == SkyFade::Never, "moon sky");
        CHECK(mars.sky && mars.sky->air && mars.sky->fade == SkyFade::Day && mars.sky->meteors && mars.sky->bodies.size() == 3, "mars sky");
        CHECK(skyboxFade(SkyFade::Day, 1) == 0 && skyboxFade(SkyFade::Day, -1) == 1 && skyboxFade(SkyFade::Never, 1) == 1, "skybox fade");
        const auto sunAtNoon = planetSkySun(solar, *moon.sky, 0);
        CHECK(sunAtNoon && sunAtNoon->y > 0.99, "moon sun overhead at noon");
        const auto sunAtDusk = planetSkySun(solar, *moon.sky, 90);
        CHECK(sunAtDusk && sunAtDusk->x < -0.99, "moon sun sets in the west (%f %f %f)", sunAtDusk->x, sunAtDusk->y, sunAtDusk->z);
        SpaceFrame sky;
        buildPlanetSky(solar, arts[0], {&*moon.sky, 30, 1000, 1}, sky);
        CHECK(sky.opaque.size() == skyVertexCount && !sky.glow.empty() && !sky.haze.empty(), "moon sky meshes (%zu box, %zu glow, %zu bodies)",
              sky.opaque.size(), sky.glow.size(), sky.haze.size());
        for (const auto& v : sky.opaque) CHECK(std::abs(glm::length(v.position) - 0) > skyBoxHalfEdge * 0.99, "skybox distance");
        for (const auto& v : sky.haze) CHECK(glm::length(v.position) > 4 && glm::length(v.position) < 40, "sky body distance %f", glm::length(v.position));
        buildPlanetSky(solar, arts[0], {&*mars.sky, 0, 0, skyboxFade(mars.sky->fade, 1)}, sky);
        CHECK(sky.opaque.empty() && !sky.haze.empty(), "mars noon hides the skybox");
        std::printf("Planet skies: mars %zu body vertices\n", sky.haze.size());
    }
    // Storms: Mars rolls for them, funnels come down, touch the ground and leave.
    {
        const auto& mars = body(solar, "mars");
        CHECK(mars.storms && std::abs(mars.storms->twister - 0.095) < 1e-9 && std::abs(mars.storms->thunder - 0.027) < 1e-9 &&
                  mars.storms->timer == 3000 && std::abs(mars.storms->color.r - 1.562) < 1e-9, "mars storm weather");
        using namespace storm;
        const auto& twister = type(Kind::Twister);
        const std::int64_t start = 100, end = start + appearTicks + twister.life + leaveTicks;
        const auto born = lifeAt(double(start), start, end, 7, 0, 1);
        CHECK(std::abs(born.reach - 0.16f) < 1e-4f && born.fade == 0 && !born.grounded(), "storm starts as a stub");
        const auto down = lifeAt(double(start + appearTicks), start, end, 7, 0, 1);
        CHECK(down.grounded() && std::abs(down.thin - 1) < 1e-4f && std::abs(down.fade - 1) < 1e-4f, "storm touches down");
        const auto gone = lifeAt(double(end), start, end, 7, 0, 1);
        CHECK(gone.reach == 0 && gone.fade == 0, "storm leaves");
        CHECK(std::abs(radius(twister, 0, 1, 1) - 0.42f * 1.25f * 12) < 1e-3f && radius(twister, 1, 1, 1) > radius(twister, 0.5f, 1, 1),
              "twister funnel widens upward");
        CHECK(layout(1, 0, 500, 3) == glm::dvec2(0), "single funnel at the centre");
        for (int i = 0; i < 5; ++i) {
            const double r = glm::length(layout(5, i, 1234, 9));
            CHECK(r > 70 * 0.87 && r < 110 * 1.13, "funnel %d orbits at %f", i, r);
        }
        CHECK(funnelCount(Kind::Thunder, 0) == 5 && funnelKind(Kind::Thunder, 1, 0) == Kind::Tornado &&
                  funnelKind(Kind::Thunder, 1, 2) == Kind::Twister && funnelCount(Kind::Tornado, 0) == 1,
              "thunder variants");
        const auto art = loadArt(std::filesystem::path(COSMOS_ASSET_DIR) / "models", std::filesystem::path(COSMOS_ASSET_DIR) / "textures/universe/misc/noise.png");
        CHECK(art && art->tornado.quads.size() == 880 && art->twister.quads.size() == 880 && art->tornado.top > 2, "funnel models");
        FunnelDraw funnel;
        funnel.base = {100, 64, -40};
        funnel.kind = Kind::Tornado;
        funnel.life = down;
        funnel.tint = glm::vec3(mars.storms->color);
        funnel.flash = 0.12f;
        funnel.phase = 3.7f;
        funnel.palette = {{"a", 1.0f}, {"b", 3.0f}};
        const glm::dvec3 eye(0, 70, -40);
        const Daylight noon;
        FunnelMesh mesh, plain;
        buildFunnel(funnel, *art, noon, eye, 4321, 2, mesh);
        buildFunnel(funnel, *art, noon, eye, 4321, -1, plain);
        CHECK(mesh.core.size() == 880 * 6 && mesh.solid.size() > 600 * 6 && mesh.shell.size() > 300 * 6 && mesh.shell.size() < 600 * 6,
              "funnel mesh: %zu solid, %zu core, %zu shell", mesh.solid.size(), mesh.core.size(), mesh.shell.size());
        CHECK(plain.solid.size() == mesh.solid.size() * 16 && !plain.core.empty() && !plain.shell.empty(), "funnel mesh without the shader");
        float top = -1e9f, low = 1e9f;
        for (const auto* part : {&mesh.solid, &mesh.core, &mesh.shell, &plain.solid, &plain.core, &plain.shell})
            for (std::size_t i = 0; i < part->size(); i += 3) {
                for (std::size_t k = i; k < i + 3; ++k) {
                    const auto& v = (*part)[k];
                    CHECK(glm::all(glm::greaterThanEqual(v.color, glm::vec4(0))) && glm::all(glm::lessThanEqual(v.color, glm::vec4(1))), "funnel colours");
                    CHECK(v.uv.x >= 0 && v.uv.x <= 1 && v.uv.y >= 0 && v.uv.y <= 1, "funnel uv %f %f", v.uv.x, v.uv.y);
                    top = std::max(top, v.position.y), low = std::min(low, v.position.y);
                }
                const auto &a = (*part)[i].position, &b = (*part)[i + 1].position, &c = (*part)[i + 2].position;
                CHECK(glm::dot(glm::cross(b - a, c - a), a) <= 1e-2f, "funnel triangles face the eye");
            }
        const auto& tornado = type(Kind::Tornado);
        CHECK(std::abs(top - float(64 + tornado.height - 70)) < 8 && low < float(64 - 70), "funnel spans the ground to %f", top);
        const auto early = mesh.core.size();
        auto unseen = funnel;
        unseen.kind = Kind::Tornado, unseen.life = born;
        buildFunnel(unseen, *art, noon, eye, 0, 0, mesh);
        CHECK(mesh.core.size() == early, "an unseen funnel draws nothing");
        const auto texture = shaderTexture(*art, {shaderNumbers(funnel, noon), shaderNumbers(funnel, noon)});
        CHECK(texture.width == 512 && texture.height == 256 && texture.pixels[(129 * 512 + 384) * 4] == 'C', "funnel shader texture");
        std::map<std::string, std::vector<SceneVertex>> debris;
        for (int t = 0; t < 4000; t += 400) {
            funnel.age = t;
            buildDebris(funnel, eye, t, 1, debris);
        }
        CHECK(debris["a"].size() > 0 && debris["b"].size() > debris["a"].size(), "flying blocks: %zu and %zu", debris["a"].size(), debris["b"].size());
        SkyMood mood;
        for (int i = 0; i < 200; ++i) mood.step({funnel}, eye, 1, 1);
        CHECK(mood.blend > 0.5 && mood.tint({1, 1, 1}).y < 0.6, "sky darkens near a tornado (%f)", mood.blend);
        for (int i = 0; i < 1000; ++i) mood.step({}, eye, 1, 1);
        CHECK(mood.blend == 0 && mood.tint({1, 1, 1}) == glm::dvec3(1), "sky clears again");
        std::printf("Storms: tornado %zu + %zu + %zu vertices, top %.0f blocks above the eye, sky %.2f\n", mesh.solid.size(), mesh.core.size(), mesh.shell.size(), top, mood.blend);
    }
    // Auroras: Earth and Mars have them, every third night, over their listed biomes.
    {
        const auto& earth = body(solar, "earth");
        const auto& mars = body(solar, "mars");
        CHECK(earth.aurora && earth.aurora->biomes.size() == 3 && std::abs(earth.aurora->gradient - 0.06) < 1e-9 &&
                  std::abs(earth.aurora->bottom.r - 0.6) < 1e-9, "earth aurora");
        CHECK(mars.aurora && mars.aurora->biomes == std::vector<std::string>{"cosmos:mars/polar_flats"} &&
                  std::abs(mars.aurora->mid.g - 0.55) < 1e-9, "mars aurora");
        CHECK(!body(solar, "moon").aurora, "no aurora on the moon");
        using namespace aurora;
        CHECK(auroraDay(0) && auroraDay(18000) && !auroraDay(24000) && !auroraDay(60000) && auroraDay(72000) && auroraDay(-72000) &&
                  !auroraDay(-1),
              "aurora nights");
        CHECK(visibility(0.5) == 1 && visibility(0) == 0 && visibility(0.25) > 0.7 && visibility(0.2) < 0.5, "aurora night sky %f %f",
              visibility(0.25), visibility(0.2));
        CHECK(inBiomes(mars.aurora->biomes, "cosmos:mars/polar_flats", {}) && !inBiomes(mars.aurora->biomes, "cosmos:mars/dunes", {}),
              "mars aurora biome");
        CHECK(inBiomes(earth.aurora->biomes, "minecraft:plains", {"c:is_cold"}) && !inBiomes(earth.aurora->biomes, "minecraft:plains", {}),
              "earth aurora tags");
        Fade fade;
        double shown = 0;
        for (int i = 0; i < 100; ++i) shown = fade.step(1, 0.05);
        CHECK(shown > 0.9 && shown <= 1, "aurora fades in %f", shown);
        for (int i = 0; i < 400; ++i) shown = fade.step(0, 0.05);
        CHECK(shown == 0, "aurora fades out");
        std::vector<SceneVertex> mesh;
        build(*earth.aurora, 0, 0, 0.01, mesh);
        CHECK(mesh.empty(), "a hidden aurora draws nothing");
        const auto started = std::chrono::steady_clock::now();
        std::size_t most = 0;
        double brightest = 0, lowest = 1e9, highest = 0, farthest = 0;
        for (const double seconds : {0.0, 137.0, 4000.0, 91234.5}) {
            mesh.clear();
            build(*earth.aurora, seconds, 1, 0.01, mesh);
            CHECK(!mesh.empty() && mesh.size() % 3 == 0, "aurora mesh at %f", seconds);
            most = std::max(most, mesh.size());
            for (std::size_t i = 0; i < mesh.size(); i += 3) {
                const auto& a = mesh[i];
                const auto n = glm::cross(mesh[i + 1].position - a.position, mesh[i + 2].position - a.position);
                CHECK(glm::dot(n, -a.position) >= -1e-6f, "aurora triangle faces the eye");
            }
            for (const auto& v : mesh) {
                for (int c = 0; c < 3; ++c) CHECK(std::isfinite(v.color[c]) && v.color[c] >= 0 && v.color[c] < 1.5f, "aurora colour %f", v.color[c]);
                CHECK(v.uv.x >= 0 && v.uv.x <= 1 && v.uv.y >= 0 && v.uv.y <= 1, "aurora uv %f %f", v.uv.x, v.uv.y);
                brightest = std::max(brightest, double(std::max({v.color.r, v.color.g, v.color.b})));
                lowest = std::min(lowest, double(v.position.y) / 0.01);
                highest = std::max(highest, double(v.position.y) / 0.01);
                farthest = std::max(farthest, double(glm::length(v.position)) / 0.01);
            }
        }
        const double millis = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / 4;
        CHECK(brightest > 0.2, "aurora is lit: %f", brightest);
        // The ribbons' dark last row ends a little below the aurora's lowest light (200).
        CHECK(lowest > 150 && highest < 1400 && farthest < fadeEnd * 1.2, "aurora height %f..%f, reach %f", lowest, highest, farthest);
        if (const char* dump = std::getenv("COSMOS_DUMP_AURORA")) {
            mesh.clear();
            build(*mars.aurora, std::atof(dump), 1, 1, mesh);
            std::ofstream file("aurora_mesh.txt");
            for (const auto& v : mesh)
                file << v.position.x << ' ' << v.position.y << ' ' << v.position.z << ' ' << v.color.r << ' ' << v.color.g << ' ' << v.color.b << ' '
                     << v.uv.x << '\n';
        }
        CHECK(rayTexture().size() == std::size_t(textureWidth) * textureHeight * 4, "aurora ray texture");
        std::printf("Auroras: up to %zu vertices, %.0f..%.0f blocks up, brightest %.2f, %.1f ms a build\n", most, lowest, highest, brightest, millis);
    }
    // Meteors: the nine rock models, their atlas, a hot one's glow and flame, and a spinning shard.
    {
        using namespace meteor;
        const auto models = loadModels(assets / "meteors.json");
        CHECK(models && models->size() == 9, "nine meteor models");
        const auto atlas = loadImage(assets / "textures" / "universe" / "misc" / "meteor_atlas.png");
        CHECK(atlas && atlas->width == 128 && atlas->height == 128 && atlas->rgba.size() == 128u * 128 * 4, "meteor atlas");
        std::size_t most = 0, flames = 0;
        double widest = 0;
        if (models) {
            for (int material = 0; material < materials; ++material)
                for (int tier = 1; tier <= tiers; ++tier) {
                    const auto found = models->find(typeName(material, tier));
                    CHECK(found != models->end() && !found->second.empty() && found->second.size() % 3 == 0, "meteor model %s",
                          typeName(material, tier).c_str());
                    if (found == models->end()) continue;
                    for (const auto& c : found->second) {
                        CHECK(c.uv.x >= 0 && c.uv.x <= 1 && c.uv.y >= 0 && c.uv.y <= 1, "meteor uv %f %f", c.uv.x, c.uv.y);
                        CHECK(std::abs(glm::length(c.normal) - 1) < 1e-3f, "meteor normal");
                        widest = std::max(widest, double(glm::length(c.position)));
                    }
                    Frame cold, hot;
                    const glm::dvec3 eye(10, 70, -4);
                    const Flight flight{{100, 120, 50}, glm::normalize(glm::dvec3(0.8, -0.5, 0.1)), material, tier, 0};
                    buildMeteor(found->second, flight, eye, 3.5, cold);
                    CHECK(cold.rock.size() == found->second.size() && cold.glow.empty() && cold.flame.empty(), "an airless meteor is plain rock");
                    CHECK(std::abs(cold.rock[0].position.x - float(100 - 10 + found->second[0].position.x)) < 1e-3f, "meteor sits where it is");
                    auto heated = flight;
                    heated.heat = 1;
                    buildMeteor(found->second, heated, eye, 3.5, hot);
                    CHECK(!hot.glow.empty() && !hot.flame.empty() && hot.flame.size() % 18 == 0, "a hot meteor glows and burns");
                    for (std::size_t i = 0; i < hot.flame.size(); ++i) {
                        const auto& v = hot.flame[i];
                        CHECK(std::isfinite(v.position.x) && v.color.a >= 0 && v.color.a <= 1, "flame vertex");
                        // The tip trails behind (from its face, which may be ahead of the middle).
                        if (v.color.a == 0)
                            CHECK(glm::dot(glm::dvec3(v.position) - (flight.position - eye), flight.heading) < 6, "flame trails behind");
                    }
                    most = std::max(most, hot.rock.size() + hot.glow.size() + hot.flame.size());
                    flames = std::max(flames, hot.flame.size() / 18);
                }
        }
        CHECK(widest > 0.5 && widest < 6, "meteor size %f", widest);
        std::vector<SceneVertex> shard;
        buildShard({5, 64, 5}, 0, 1, {5, 64, 5}, shard);
        CHECK(shard.size() == 36, "shard cube");
        for (std::size_t i = 0; i < shard.size(); i += 3) {
            const auto n = glm::cross(shard[i + 1].position - shard[i].position, shard[i + 2].position - shard[i].position);
            const auto mid = (shard[i].position + shard[i + 1].position + shard[i + 2].position) / 3.0f - glm::vec3(0, 0.2f, 0);
            CHECK(glm::dot(n, mid) > 0, "shard faces outward");
        }
        shard.clear();
        buildShard({5, 64, 5}, 37.5, 1.3, {5, 64, 5}, shard);
        for (const auto& v : shard) CHECK(std::abs(glm::length(v.position - glm::vec3(0, 0.2f, 0)) - 0.2f * std::sqrt(3.0f)) < 1e-4f, "shard spins about its middle");
        std::printf("Meteors: 9 models up to %.1f blocks across, hot meteor up to %zu vertices (%zu flames)\n", widest * 2, most, flames);
    }
    std::printf("Universe verified: 4 systems, seamless atlases, windings, bounds, depth slots, shadows, dust, flares and close-up surfaces\n");
}
