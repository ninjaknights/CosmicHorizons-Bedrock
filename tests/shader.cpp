// Runs shaders/space.hlsl on a real Direct3D 12 device, exactly as the game would get it: the
// game's own material files go through patchMaterial, and the pipelines use the game's vertex
// shaders with our fragment shaders. Checks that
//   - every replaced shader still draws ordinary meshes the same as the game's own, and
//   - the black hole matches the CPU reference (BlackHoleView.cpp) from several viewpoints, and
//   - clouds match the CPU bake (CloudField.cpp), ring sheets the ring's own strip and tornadoes
//     storm::shade.
// With an image prefix, also writes pictures of whole scenes as the game would show them.
// Usage: shader-test <game folder>/data/renderer/materials [image prefix]
#include "AuroraReference.h"
#include "Gpu.h"
#include "weather/Tornado.h"

#include <random>

using namespace cosmos;
using namespace gpu;

namespace {
const std::filesystem::path assets = COSMOS_ASSET_DIR;
int failures = 0;
void check(bool ok, std::string const& what) {
    if (!ok) std::printf("FAILED: %s\n", what.c_str()), ++failures;
}

StarSystem const& systemWith(char const* body) {
    for (const auto& system : universe().systems)
        if (system.find(body) >= 0) return system;
    throw std::runtime_error(std::string(body) + " missing");
}

std::map<std::string, std::vector<float>> cameraValues(CameraView const& view) {
    std::map<std::string, std::vector<float>> values;
    values["u_proj"] = floats(glm::mat4(view.projection)), values["u_view"] = floats(glm::mat4(view.view));
    values["u_viewProj"] = floats(glm::mat4(view.projection * view.view)), values["u_model"] = floats(glm::mat4(1));
    // Thick fog, which must not reach our layers.
    values["FogControl"] = values["FogAndDistanceControl"] = {0, 0.1f, 10, 0};
    values["FogColor"] = {1, 0, 1, 1}, values["UVAnimation"] = {0, 0, 1, 1};
    values["HudOpacity"] = {1}, values["CurrentColor"] = {1, 1, 1, 1};
    return values;
}

// A planet with clouds that do not drift or change, and a ring without dust, around a star.
struct LayerTest {
    StarSystem system{"test", "Test", "cosmos:test", {}, {}};
    atlas::GeneratedAtlas art;
    ShaderTexture clouds{4, 2};
    std::vector<glm::vec4> strip;

    LayerTest() {
        auto earth = systemWith("earth").bodies[std::size_t(systemWith("earth").find("earth"))];
        auto saturn = systemWith("saturn").bodies[std::size_t(systemWith("saturn").find("saturn"))];
        Body star;
        star.id = "star", star.kind = BodyKind::Star, star.center = {40000, systemLift, 0}, star.edge = 1000;
        earth.center = {0, systemLift, 0}, earth.orbit = earth.spin = 0, earth.light = 0, earth.parent = -1, earth.atmosphere.reset();
        earth.night.clear();
        earth.clouds->speed = earth.clouds->morph = 0;
        earth.rings = saturn.rings;
        earth.rings[0].particles.reset();
        earth.rings[0].inner = earth.edge, earth.rings[0].outer = earth.edge * 2;
        system.bodies = {star, earth};
        art = atlas::generate(system, assets / "textures");
        clouds = clouds::bake(art.lattice, *earth.clouds);
        strip = art.rings[1][0].strip;
    }

    void run(Gpu& gpu, Shader const& vs, Shader const& ps, std::string const& label) {
        const auto& planet = system.bodies[1];
        const int width = 640, height = 640;
        const auto state = gpu.pipeline(vs.code, ps.code);
        const auto turn = bodyRotation(system, 1, 0), ringTurn = modelRotation(planet.rings[0].rotation);
        const struct {
            glm::dvec3 from;
            bool ring;
        } shots[] = {{turn * glm::dvec3(0, 0.2, -1) * planet.edge * 1.2, false}, {ringTurn * glm::dvec3(0.2, 1, 0.3) * planet.edge * 4.0, true}};
        for (const auto& shot : shots) {
            const auto camera = planet.center + shot.from;
            CameraView view{glm::lookAt(glm::dvec3(0), -glm::normalize(shot.from), glm::dvec3(0, 0.3, 1)), glm::perspectiveRH_ZO(glm::radians(60.0), 1.0, 0.05, 1000.0), true, true, {1}};
            SpaceFrame frame;
            buildSpaceFrame(system, art, camera, 777, frame, &view);
            const auto layer = std::find_if(frame.layers.begin(), frame.layers.end(), [&](auto const& l) { return (l.kind == SpaceFrame::ShaderLayer::Ring) == shot.ring; });
            if (layer == frame.layers.end()) return check(false, label + " layer made");
            const auto texture = shot.ring ? rings::shaderTexture(art.rings[1][0], layer->numbers) : clouds;
            gpu.setTexture(texture.pixels, texture.width, texture.height);
            const auto values = cameraValues(view);
            const auto pixels = gpu.draw(state.Get(), meshOf(layer->vertices), uniforms(vs, values), uniforms(ps, values), width, height);
            const auto unproject = glm::inverse(view.projection * view.view);
            int compared = 0, covered = 0, off = 0;
            for (int y = 3; y < height; y += 7)
                for (int x = 3; x < width; x += 7) {
                    const auto p = unproject * glm::dvec4((x + 0.5) / width * 2 - 1, 1 - (y + 0.5) / height * 2, 0.5, 1);
                    const auto frameOf = shot.ring ? ringTurn : turn;
                    const auto origin = shot.from * frameOf, ray = glm::normalize(glm::dvec3(p) / p.w) * frameOf;
                    double expected = 0;
                    if (shot.ring) {
                        const auto hit = origin - ray * (origin.y / ray.y);
                        const double a = std::abs(hit.x), b = std::abs(hit.z), m = std::max(a, b);
                        const double radius = m * std::pow(std::pow(a / m, 32) + std::pow(b / m, 32), 1 / 32.0);
                        const double at = (radius - planet.rings[0].inner) / (planet.rings[0].outer - planet.rings[0].inner);
                        // Averaged over a pixel's width, as the shader does.
                        double sum = 0;
                        for (int k = -8; k <= 8; ++k) {
                            const double u = at + k / 16.0 * (2 * planet.edge * 4 * 0.6 / width) / planet.edge;
                            sum += u < 0 || u > 1 ? 0 : strip[std::size_t(u * double(strip.size() - 1))].a;
                        }
                        expected = sum / 17;
                        if (expected < 0.035) expected = 0;
                    } else {
                        const double half = planet.edge / 2 * 1.015;
                        double enter = 0, leave = 1e12;
                        for (int axis = 0; axis < 3; ++axis) {
                            const double u = (-half - origin[axis]) / ray[axis], v = (half - origin[axis]) / ray[axis];
                            enter = std::max(enter, std::min(u, v)), leave = std::min(leave, std::max(u, v));
                        }
                        if (enter < leave) {
                            const auto hit = glm::floor((origin + ray * enter) / half * 256.00256) / 256.0;
                            expected = std::min(clouds::density(art.lattice, hit, *planet.clouds, 1), planet.clouds->color.a);
                        }
                    }
                    const auto* got = &pixels[(std::size_t(y) * width + std::size_t(x)) * 4];
                    // Clouds dim toward the night side by up to a fifth.
                    const double alpha = got[3] / 255.0;
                    const bool same = shot.ring ? std::abs(alpha - expected) < 0.08 : alpha >= expected * 0.79 - 0.13 && alpha <= expected + 0.13;
                    ++compared, covered += got[3] > 0, off += !same;
                }
            std::printf("  %-12s %5.2f ms, covers %4.1f%%, %.2f%% of pixels differ\n", shot.ring ? "ring sheet" : "clouds", gpu.milliseconds, covered * 100.0 / compared, off * 100.0 / compared);
            check(covered > compared / 10, label + " layer visible");
            check(off <= compared * 0.06, label + (shot.ring ? " ring sheet matches its strip" : " clouds match the CPU bake"));
        }
    }
};

// A tornado on its own: the shader against the same formula on the processor.
storm::FunnelDraw testFunnel(storm::Kind kind) {
    storm::FunnelDraw f;
    f.base = {-20, 0, -150}, f.kind = kind, f.life = {1, 1, 1}, f.tint = {1.562f, 0.922f, 0.505f}, f.phase = 13.7f, f.age = 2000, f.lean = {0.08, 0.03};
    f.ground = {0.45f, 0.24f, 0.12f}, f.flash = 0.55f, f.seed = 5;
    f.palette = {{"rock", 1.0f}};
    return f;
}
void checkStorm(Gpu& gpu, storm::Art const& art, Shader const& vs, Shader const& ps, std::string const& label) {
    const int width = 480, height = 480;
    const auto state = gpu.pipeline(vs.code, ps.code);
    const auto f = testFunnel(storm::Kind::Tornado);
    const storm::Daylight sun{glm::normalize(glm::dvec3(0.5, 0.8, 0.6)), {0.5f, 0.35f, 0.25f}, 0.1};
    const double ticks = 3000;
    storm::FunnelMesh mesh;
    storm::buildFunnel(f, art, sun, {0, 20, 0}, ticks, 3, mesh);
    const auto numbers = storm::shaderNumbers(f, sun);
    const auto texture = storm::shaderTexture(art, {{}, {}, {}, numbers});
    gpu.setTexture(texture.pixels, texture.width, texture.height);
    // Single triangles filling the view, so each pixel is one known point of the surface.
    const CameraView view{glm::dmat4(1), glm::perspectiveRH_ZO(glm::radians(90.0), 1.0, 0.05, 1000.0)};
    const auto values = cameraValues(view);
    int compared = 0, off = 0;
    double worst = 0;
    for (const auto* part : {&mesh.core, &mesh.shell})
        for (std::size_t t = 0; t < part->size() / 3; t += part->size() / 3 / 12) {
            std::vector<SceneVertex> triangle((*part).begin() + std::ptrdiff_t(t * 3), (*part).begin() + std::ptrdiff_t(t * 3 + 3));
            const glm::vec3 at[] = {{-1.9f, -0.95f, -1}, {1.9f, -0.95f, -1}, {0, 0.95f, -1}};
            for (int k = 0; k < 3; ++k) triangle[std::size_t(k)].position = at[k];
            const auto pixels = gpu.draw(state.Get(), meshOf(triangle), uniforms(vs, values), uniforms(ps, values), width, height);
            for (int y = 60; y < height - 40; y += 23)
                for (int x = 200; x < 280; x += 11) {
                    const glm::dvec2 p((x + 0.5) / width * 2 - 1, 1 - (y + 0.5) / height * 2);
                    const double c = (p.y + 0.95) / 1.9, a = (1 - c) / 2 - p.x / 3.8, b = 1 - c - a;
                    const auto byte = [&](int k, int channel) { return std::floor(std::clamp(double(triangle[std::size_t(k)].color[channel]), 0.0, 1.0) * 255) / 255; };
                    const auto at3 = [&](double v0, double v1, double v2) { return v0 * a + v1 * b + v2 * c; };
                    const double h = at3(byte(0, 0), byte(1, 0), byte(2, 0)), light = at3(byte(0, 3), byte(1, 3), byte(2, 3));
                    const auto uv = glm::dvec2(triangle[0].uv) * a + glm::dvec2(triangle[1].uv) * b + glm::dvec2(triangle[2].uv) * c;
                    const double cell = uv.y * 32;
                    const auto expected = storm::shade(f, art, sun, {uv.x * 2 - 0.5, (cell - std::floor(cell) - 0.25) * 2}, h, light,
                                                       1 / glm::length(glm::dvec3(p, -1)), std::floor(ticks / 20 / 900 * 65536) / 65536 * 900, part == &mesh.shell);
                    const auto* got = &pixels[(std::size_t(y) * width + std::size_t(x)) * 4];
                    if (part == &mesh.core && got[3] == 0) continue; // Dissolved at the top.
                    double difference = std::abs(std::clamp(expected.a, 0.0, 1.0) * 255 - got[3]);
                    for (int k = 0; k < 3; ++k) difference = std::max(difference, std::abs(std::clamp(expected[k], 0.0, 1.0) * 255 - got[k]));
                    ++compared, off += difference > 5, worst = std::max(worst, difference);
                }
        }
    std::printf("  %-12s %d points, %d differ, largest %.1f/255\n", "tornado", compared, off, worst);
    check(compared > 500 && off <= compared * 0.02, label + " tornado matches the CPU");
}

// The aurora: our shader over the pillars against the original worked out pixel by pixel.
void checkAurora(Gpu& gpu, Shader const& vs, Shader const& ps, std::string const& label, char const* picture) {
    using namespace auroratest;
    const auto& colors = *systemWith("earth").bodies[std::size_t(systemWith("earth").find("earth"))].aurora;
    const auto add = gpu.pipeline(vs.code, ps.code, Gpu::Blend::Add);
    const double seconds = 100, scale = 0.0125;
    const Camera camera(0.4, 0.8, 1.22);
    const auto field = aurora::field(seconds);
    std::vector<SceneVertex> mesh;
    aurora::buildPillars(field, scale, mesh);
    // Stepped back, as the third person is: the eye is not where the world's drawing starts.
    const glm::dvec3 step(1.5, 2, -3);
    for (auto& v : mesh) v.position += glm::vec3(step);
    const auto texture = aurora::shaderTexture(colors, field, 1, step);
    gpu.setTexture(texture.pixels, texture.width, texture.height);
    const CameraView view{glm::lookAt(step, step + camera.ahead, glm::dvec3(0, 1, 0)), glm::perspectiveRH_ZO(1.22, double(W) / H, 0.05, 1000.0)};
    const auto values = cameraValues(view);
    const auto pixels = gpu.draw(add.Get(), meshOf(mesh), uniforms(vs, values), uniforms(ps, values), W, H);
    const auto expected = reference(colors, seconds, camera);
    double sum = 0, off = 0;
    int bad = 0;
    for (int i = 0; i < W * H; ++i) {
        const double want = std::min(expected[std::size_t(i)].g, 1.0) * 255, got = pixels[std::size_t(i) * 4 + 1];
        sum += want, off += std::abs(want - got), bad += std::abs(want - got) > 8;
    }
    std::printf("  %-12s %5.2f ms, %zu pillars, light off by %.2f%%, %.2f%% of pixels differ\n", "aurora", gpu.milliseconds, field.pillars.size(), 100 * off / sum, 100.0 * bad / (W * H));
    check(sum > 1e5 && off < sum * 0.06 && bad < W * H * 0.01, label + " aurora matches Cosmic Horizons");
    if (picture) writePam(std::string(picture) + "_aurora.pam", pixels, W, H);
}

// The storm as the game shows it: solid body, flying blocks, then core and shell over them.
Bytes drawStorm(Gpu& gpu, storm::Art const& art, Shader const& vs, Shader const& ps, std::vector<storm::FunnelDraw> const& funnels, storm::Daylight const& sun,
                double ticks, bool shaders, int width, int height) {
    storm::FunnelMesh mesh;
    std::vector<std::vector<float>> rows;
    std::map<std::string, std::vector<SceneVertex>> debris;
    const glm::dvec3 eye(0, 4, 0);
    for (std::size_t i = 0; i < funnels.size(); ++i) {
        storm::buildFunnel(funnels[i], art, sun, eye, ticks, shaders ? int(i) : -1, mesh);
        rows.push_back(storm::shaderNumbers(funnels[i], sun));
        storm::buildDebris(funnels[i], eye, ticks, 1, debris);
    }
    const auto texture = storm::shaderTexture(art, rows);
    gpu.setTexture(Bytes(16, 255), 2, 2, 0);
    gpu.setTexture(texture.pixels, texture.width, texture.height, 1);
    gpu.setTexture({150, 84, 44, 255, 130, 72, 38, 255, 140, 78, 40, 255, 160, 90, 48, 255}, 2, 2, 2);
    std::vector<SceneVertex> ground, sky;
    const auto quad = [](std::vector<SceneVertex>& out, glm::vec3 a, glm::vec3 b, glm::vec3 c, glm::vec3 d, glm::vec4 color) {
        for (const auto& p : {a, b, c, a, c, d}) out.push_back({p, glm::vec2(0.25f), color});
    };
    quad(ground, {-900, -4, 5}, {900, -4, 5}, {900, -4, -900}, {-900, -4, -900}, {0.36f, 0.2f, 0.11f, 1});
    quad(ground, {-900, -10, -900}, {900, -10, -900}, {900, 900, -900}, {-900, 900, -900}, glm::vec4(sun.sky, 1));
    const auto opaque = gpu.pipeline(vs.code, ps.code, Gpu::Blend::Opaque), alpha = gpu.pipeline(vs.code, ps.code, Gpu::Blend::Alpha);
    const CameraView view{glm::lookAt(glm::dvec3(0), glm::dvec3(0, 0.42, -1), glm::dvec3(0, 1, 0)), glm::perspectiveRH_ZO(glm::radians(70.0), double(width) / height, 0.05, 2000.0)};
    auto values = cameraValues(view);
    values["FogControl"] = values["FogAndDistanceControl"] = {9000, 10000, 10000, 0};
    std::vector<Gpu::Draw> draws{{opaque.Get(), meshOf(ground), 0}, {opaque.Get(), meshOf(mesh.solid), 0}};
    for (const auto& [name, blocks] : debris) draws.push_back({opaque.Get(), meshOf(blocks), 2});
    draws.push_back({alpha.Get(), meshOf(mesh.core), shaders ? 1 : 0});
    draws.push_back({alpha.Get(), meshOf(mesh.shell), shaders ? 1 : 0});
    return gpu.draw(draws, uniforms(vs, values), uniforms(ps, values), width, height);
}
}

int main(int argc, char** argv) try {
    if (argc < 2) return std::printf("usage: shader-test <game folder>/data/renderer/materials [image prefix]\n"), 2;
    const auto replacements = shaders::readReplacements(readFile(assets / "shaders" / "space.bin"));
    check(!replacements.shaders.empty(), "space.bin loads");

    setUniverseRoot(assets / "universe");
    StarSystem const* gaia = &systemWith("gaia");
    LayerTest layers;
    const auto storms = storm::loadArt(assets / "models", assets / "textures" / "universe" / "misc" / "noise.png");
    if (!storms) throw std::runtime_error("storm models missing");
    const auto art = atlas::generate(*gaia, assets / "textures");
    const auto index = std::size_t(gaia->find("gaia"));
    const auto center = bodyCenter(*gaia, index, 0);
    const auto tilt = bodyRotation(*gaia, index, 0);
    const double edge = gaia->bodies[index].edge;
    struct Spot {
        char const* name;
        glm::dvec3 camera, look;
    };
    const Spot spots[] = {{"arrival", center + glm::normalize(glm::dvec3(0.3, 0.12, 1)) * edge * 3.0, center},
                          {"edge_on", center + tilt * glm::dvec3(0, 900, 30000), center},
                          {"above", center + tilt * glm::dvec3(0, 26000, 9000), center},
                          {"far", center + tilt * glm::dvec3(20000, 12000, 90000), center},
                          {"very_far", center + tilt * glm::dvec3(200000, 120000, 900000), center},
                          {"screenshot", {75942, 24034.6, 23539}, center},
                          {"turned", {76573, 23553, 21159}, center + glm::dvec3(9000, 2000, 0)},
                          {"inside", center + tilt * glm::dvec3(edge * 0.3, edge * 0.1, edge * 0.2), center},
                          {"inside_away", center + tilt * glm::dvec3(edge * 0.3, edge * 0.1, edge * 0.2), center + tilt * glm::dvec3(edge, edge * 0.2, 0)}};

    std::mt19937 random(7);
    for (const bool software : {false, true}) {
        Gpu gpu(software);
        for (const std::string material : {"MeshFallbackPosUVNormalColor", "Particle"}) {
            const auto file = readFile(std::filesystem::path(argv[1]) / (material + ".material.bin"));
            const auto patched = shaders::patchMaterial(file, replacements);
            check(shaders::patchMaterial(file, {}).material == file, material + " copied unchanged without replacements");
            if (argc > 2) std::ofstream(std::string(argv[2]) + "_" + material + ".material.bin", std::ios::binary).write(reinterpret_cast<char const*>(patched.material.data()), std::streamsize(patched.material.size()));
            const auto before = shadersOf(file), after = shadersOf(patched.material);
            check(before.size() == after.size() && before.size() % 8 == 0, material + " keeps its shaders");
            check(patched.replaced == (material == "Particle" ? 8 : 40), material + ": replaced " + std::to_string(patched.replaced));
            std::map<std::string, bool> done;
            for (std::size_t i = 0; i < after.size(); ++i) {
                if (after[i].vertex || after[i].code == before[i].code) {
                    check(after[i].code == before[i].code, "vertex shaders untouched");
                    continue;
                }
                Shader const* vs = nullptr;
                for (std::size_t k = i / 8 * 8; k < i / 8 * 8 + 8; ++k)
                    if (after[k].vertex && after[k].platform == after[i].platform) vs = &after[k];
                const auto label = std::string(software ? "WARP " : "GPU ") + material.substr(0, 8) + " " + after[i].platform;
                // Instanced vertex shaders take per-instance data this test does not set up.
                if (!vs || done[label + std::to_string(after[i].code.size()) + std::to_string(before[i].code.size()) + std::string(before[i].code.begin() + 4, before[i].code.begin() + 12)]) continue;
                done[label + std::to_string(after[i].code.size()) + std::to_string(before[i].code.size()) + std::string(before[i].code.begin() + 4, before[i].code.begin() + 12)] = true;
                const auto original = gpu.pipeline(vs->code, before[i].code), ours = gpu.pipeline(vs->code, after[i].code);

                // Ordinary meshes: random quads, colours, fog and tints.
                {
                    Bytes noise(64 * 64 * 4);
                    for (auto& byte : noise) byte = std::uint8_t(random());
                    gpu.setTexture(noise, 64, 64);
                    int worst = 0;
                    for (int round = 0; round < 6; ++round) {
                        const auto unit = [&] { return float(random() % 1001) / 1000; };
                        std::vector<Vertex> mesh;
                        for (int t = 0; t < 300; ++t) {
                            Vertex v{{unit() * 2 - 1, unit() * 2 - 1, unit()}, {std::uint8_t(random()), std::uint8_t(random()), std::uint8_t(random()), std::uint8_t(random())}, {0, 1, 0, 0}, {unit() * 2, unit() * 2}};
                            mesh.push_back(v);
                        }
                        std::map<std::string, std::vector<float>> values;
                        const glm::mat4 identity(1);
                        for (const auto name : {"u_proj", "u_view", "u_viewProj", "u_model"}) values[name] = floats(identity);
                        values["FogControl"] = values["FogAndDistanceControl"] = {0.2f, 0.9f, 1, 0};
                        values["FogColor"] = {unit(), unit(), unit(), 1};
                        values["UVAnimation"] = {0, 0, 1, 1};
                        values["OverlayColor"] = {unit(), unit(), unit(), round % 2 ? unit() : 0};
                        values["HudOpacity"] = {round < 3 ? 1 : unit()};
                        values["AlphaMaskedTint"] = {round == 4 ? 1.0f : 0.0f};
                        values["CurrentColor"] = {unit(), unit(), unit(), unit()};
                        values["TileLightColor"] = {1, 1, 1, 1};
                        const auto a = gpu.draw(original.Get(), mesh, uniforms(*vs, values), uniforms(before[i], values), 256, 256);
                        const auto b = gpu.draw(ours.Get(), mesh, uniforms(*vs, values), uniforms(after[i], values), 256, 256);
                        check(std::count(a.begin(), a.end(), 0) < std::ptrdiff_t(a.size()) / 2, label + " ordinary mesh visible");
                        for (std::size_t k = 0; k < a.size(); ++k) worst = std::max(worst, std::abs(int(a[k]) - int(b[k])));
                    }
                    check(worst <= 1, label + " ordinary meshes differ by " + std::to_string(worst));
                    std::printf("%-22s ordinary meshes: largest difference %d/255\n", label.c_str(), worst);
                }

                layers.run(gpu, *vs, after[i], label);
                checkStorm(gpu, *storms, *vs, after[i], label);
                checkAurora(gpu, *vs, after[i], label, argc > 2 && !software ? argv[2] : nullptr);

                // The black hole against the CPU reference.
                const int width = software ? 480 : 1280, height = software ? 270 : 720;
                bool uploaded = false;
                for (const auto& spot : spots) {
                    CameraView view{glm::lookAt(glm::dvec3(0), glm::normalize(spot.look - spot.camera), glm::dvec3(0, 1, 0)),
                                    glm::perspectiveRH_ZO(glm::radians(70.0), 16.0 / 9, 0.05, 1000.0), true};
                    SpaceFrame frame;
                    const double ticks = 1000;
                    buildSpaceFrame(*gaia, art, spot.camera, ticks, frame, &view);
                    if (!frame.holeRequest) {
                        check(false, "hole requested");
                        continue;
                    }
                    const auto& request = *frame.holeRequest;
                    if (!uploaded) gpu.setTexture(hole::shaderTexture(art, hole::shaderConstants(request)), hole::shaderTextureWidth, hole::shaderTextureHeight);
                    uploaded = true;
                    std::vector<Vertex> mesh;
                    double reach = 0;
                    for (const auto& v : hole::shaderCube(request, frame.holeScale)) {
                        Vertex out{{v.position.x, v.position.y, v.position.z}, {}, {0, 1, 0, 0}, {v.uv.x, v.uv.y}};
                        for (int c = 0; c < 4; ++c) out.color[c] = std::uint8_t(std::min(v.color[c], 1.0f) * 255);
                        mesh.push_back(out);
                        reach = std::max(reach, double(glm::length(v.position)));
                    }
                    check(reach <= sceneRadius * 1.01, std::string(spot.name) + " cube within the scene");
                    std::map<std::string, std::vector<float>> values;
                    values["u_proj"] = floats(glm::mat4(view.projection)), values["u_view"] = floats(glm::mat4(view.view));
                    values["u_viewProj"] = floats(glm::mat4(view.projection * view.view)), values["u_model"] = floats(glm::mat4(1));
                    // Thick fog, which must not reach the hole.
                    values["FogControl"] = values["FogAndDistanceControl"] = {0, 0.1f, 10, 0};
                    values["FogColor"] = {1, 0, 1, 1}, values["UVAnimation"] = {0, 0, 1, 1};
                    values["HudOpacity"] = {1}, values["CurrentColor"] = {1, 1, 1, 1};
                    const auto pixels = gpu.draw(ours.Get(), mesh, uniforms(*vs, values), uniforms(after[i], values), width, height);
                    const double ms = gpu.milliseconds;
                    // Edges of the pixel-art disc fall on either side of a pixel, so a few may differ.
                    const auto unproject = glm::inverse(view.projection * view.view);
                    int compared = 0, covered = 0, off = 0;
                    double total = 0;
                    for (int y = 1; y < height; y += 5)
                        for (int x = 1; x < width; x += 5) {
                            const auto p = unproject * glm::dvec4((x + 0.5) / width * 2 - 1, 1 - (y + 0.5) / height * 2, 0.5, 1);
                            const auto expected = glm::clamp(hole::shade(request, glm::dvec3(p) / p.w), 0.0, 1.0);
                            const auto* got = &pixels[(std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4];
                            double difference = std::abs(expected.a * 255 - got[3]);
                            for (int c = 0; c < 3; ++c) difference = std::max(difference, std::abs(expected[c] * expected.a * 255 - got[c] * got[3] / 255.0));
                            ++compared, covered += got[3] > 0, off += difference > 6, total += difference;
                        }
                    std::printf("  %-12s %5.2f ms, covers %4.1f%%, %.2f%% of pixels differ, mean %.2f/255\n", spot.name, ms, covered * 100.0 / compared, off * 100.0 / compared, total / compared);
                    check(off <= compared * 0.015, label + " " + spot.name + " matches the CPU");
                    if (spot.name != std::string("very_far")) check(covered > 0, label + " " + spot.name + " visible");
                    if (argc > 2 && !software && material[0] == 'M' && after[i].platform == "SM60") writePam(std::string(argv[2]) + "_" + spot.name + ".pam", pixels, width, height);
                }
            }
        }
    }
    if (argc > 2) {
        Gpu gpu(false);
        const auto [vs, ps] = patchedPair(readFile(std::filesystem::path(argv[1]) / "Particle.material.bin"), replacements, "SM60");
        const int width = 1920, height = 1080;
        const auto projection = glm::perspectiveRH_ZO(glm::radians(70.0), double(width) / height, 0.05, 1000.0);
        const auto shoot = [&](SceneRenderer& scene, std::string const& name, glm::dvec3 camera, glm::dvec3 look, glm::dvec3 up, double ticks) {
            const auto started = std::chrono::steady_clock::now();
            auto pixels = scene.draw(camera, glm::lookAt(glm::dvec3(0), glm::normalize(look), up), projection, ticks, width, height);
            for (std::size_t k = 3; k < pixels.size(); k += 4) pixels[k] = 255;
            writePam(std::string(argv[2]) + "_scene_" + name + ".pam", pixels, width, height);
            std::printf("scene %-18s graphics card %.2f ms, %zu particles (%.0f ms in all)\n", name.c_str(), gpu.milliseconds, scene.frame.dust,
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
        };
        {
            const auto tornado = testFunnel(storm::Kind::Tornado);
            auto twister = testFunnel(storm::Kind::Twister), distant = tornado;
            twister.base = {60, 0, -110}, twister.phase = 40, twister.seed = 11;
            distant.base = {-190, 0, -260}, distant.phase = 77, distant.life = {0.6f, 0.8f, 1};
            const storm::Daylight sun{glm::normalize(glm::dvec3(0.5, 0.8, 0.6)), {0.45f, 0.36f, 0.26f}, 0};
            for (const bool shaders : {true, false}) {
                auto pixels = drawStorm(gpu, *storms, vs, ps, {distant, tornado, twister}, sun, 3000, shaders, width, height);
                for (std::size_t k = 3; k < pixels.size(); k += 4) pixels[k] = 255;
                writePam(std::string(argv[2]) + (shaders ? "_storm.pam" : "_storm_plain.pam"), pixels, width, height);
                std::printf("storm picture: graphics card %.2f ms\n", gpu.milliseconds);
            }
        }
        const auto& solar = systemWith("earth");
        const auto solarArt = atlas::generate(solar, assets / "textures");
        SceneRenderer sun(gpu, vs, ps, solar, solarArt, assets / "textures");
        for (const double ticks : {1000.0, 1200.0, 1400.0})
            for (const char* id : {"earth", "venus"}) {
                const auto index = std::size_t(solar.find(id));
                const auto center = bodyCenter(solar, index, ticks), toSun = glm::normalize(bodyCenter(solar, 0, ticks) - center);
                const auto from = glm::normalize(toSun + glm::dvec3(0.2, 0.5, 0.3)) * solar.bodies[index].edge * 1.5;
                shoot(sun, id + std::to_string(int(ticks)), center + from, -from, {0, 1, 0}, ticks);
            }
        const auto rings = [&](SceneRenderer& scene, StarSystem const& system, char const* id) {
            const auto index = std::size_t(system.find(id));
            const auto center = bodyCenter(system, index, 1000);
            const auto& ring = system.bodies[index].rings[0];
            const auto turn = modelRotation(ring.rotation);
            const auto toLight = bodyCenter(system, std::size_t(system.bodies[index].light), 1000) - center;
            const double day = (glm::transpose(turn) * toLight).x < 0 ? -1 : 1; // On the planet's lit side.
            const auto inRing = [&](double across, double up) { return turn * glm::dvec3((ring.inner + (ring.outer - ring.inner) * across) * day, up, 0); };
            const auto wide = glm::normalize(glm::normalize(toLight) + turn * glm::dvec3(0, 0.6, 0)) * ring.outer * 2.2;
            shoot(scene, std::string(id) + "_wide", center + wide, -wide, {0, 1, 0}, 1000);
            shoot(scene, std::string(id) + "_above", center + inRing(0.6, 150), turn * glm::dvec3(-0.3, -0.25, 1), turn * glm::dvec3(0, 1, 0), 1000);
            shoot(scene, std::string(id) + "_near", center + inRing(0.6, 25), turn * glm::dvec3(-0.3, -0.15, 1), turn * glm::dvec3(0, 1, 0), 1000);
            shoot(scene, std::string(id) + "_inside", center + inRing(0.6, 4), turn * glm::dvec3(-0.5, 0, 1), turn * glm::dvec3(0, 1, 0), 1000);
        };
        rings(sun, solar, "saturn");
        SceneRenderer hole(gpu, vs, ps, *gaia, art, assets / "textures");
        rings(hole, *gaia, "erebus");
        const auto& b1400 = systemWith("j1407b");
        const auto farArt = atlas::generate(b1400, assets / "textures");
        SceneRenderer wide(gpu, vs, ps, b1400, farArt, assets / "textures");
        rings(wide, b1400, "j1407b");
    }
    std::printf(failures ? "%d checks failed\n" : "Shader verified.\n", failures);
    return failures != 0;
} catch (std::exception const& error) {
    std::printf("FAILED: %s\n", error.what());
    return 1;
}
