#include "rendering/meshes/SpaceMeshes.h"
#include "atmosphere/CubeAtmosphere.h"
#include "rendering/lighting/Wrap.h"
#include "rendering/meshes/CubeFaces.h"
#include "rendering/meshes/RingDust.h"
#include "rendering/textures/AccretionDisc.h"
#include "rendering/textures/CloudTexture.h"
#include "rendering/textures/RingTexture.h"
#include "rendering/textures/SurfaceDetail.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/mat3x3.hpp>
#include <glm/matrix.hpp>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace cosmos {
namespace {
// A vertex in a body's own frame: the point (in half-edges for cubes, blocks for rings, shader
// units for discs) and the shading normal. Cubes shade with sphere normals, as the Cosmic
// Horizons cube shard does (Normal(Position)).
struct LocalVertex {
    glm::dvec3 point;
    glm::dvec3 normal;
    glm::vec2 uv;
};

// Rings share vertices between triangles: their shadows are worked out once per vertex.
struct IndexedMesh {
    std::vector<LocalVertex> vertices;
    std::vector<std::uint32_t> indices;
};

struct BodyMeshes {
    std::vector<LocalVertex> surface, night, clouds;
    std::vector<IndexedMesh> rings, sheets;
    std::vector<LocalVertex> disc;
};

struct StaticScene {
    std::vector<BodyMeshes> bodies;
    std::vector<SceneVertex> sky; // Already camera-relative.
    std::vector<LocalVertex> horizon;
    std::vector<LocalVertex> detail; // A planet cube with UVs into a SurfaceDetail texture.
    std::vector<LocalVertex> clouds; // The same for a cloud texture.
    glm::vec2 white;
};

constexpr double slotGap = 1.02;       // Depth margin between neighbouring bodies.
constexpr double cloudShell = 1.015;   // CLOUD_SCALE_RATIO.
constexpr double ringShadow = 0.85;    // How much light a fully opaque ring stops.

double smoothstep(double edge0, double edge1, double x) {
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

glm::dmat3 aboutY(double radians) { return glm::dmat3(glm::rotate(glm::dmat4(1), radians, glm::dvec3(0, 1, 0))); }

// Emits p0 p1 p2 / p0 p2 p3. The front side faces along cross(p1 - p0, p2 - p0).
void quad(std::vector<SceneVertex>& out, std::array<glm::vec3, 4> const& p, std::array<glm::vec2, 4> const& uv, glm::vec4 color) {
    for (int i : {0, 1, 2, 0, 2, 3}) out.push_back({p[i], uv[i], color});
}

// Keeps a triangle's front toward the camera at the origin (the additive pass may cull).
void faceCamera(std::vector<SceneVertex>& out, SceneVertex a, SceneVertex b, SceneVertex c) {
    const auto n = glm::cross(glm::dvec3(b.position - a.position), glm::dvec3(c.position - a.position));
    if (glm::dot(n, -glm::dvec3(a.position)) < 0) std::swap(b, c);
    out.push_back(a), out.push_back(b), out.push_back(c);
}

bool facesCamera(SceneVertex const& a, SceneVertex const& b, SceneVertex const& c) {
    const auto n = glm::cross(glm::dvec3(b.position - a.position), glm::dvec3(c.position - a.position));
    return glm::dot(n, -glm::dvec3(a.position)) > 0;
}

template <class Uv>
void appendCube(std::vector<LocalVertex>& out, int steps, Uv&& uvAt) {
    for (std::size_t f = 0; f < cubeFaces.size(); ++f) {
        const auto& face = cubeFaces[f];
        for (int j = 0; j < steps; ++j) {
            for (int i = 0; i < steps; ++i) {
                const double us[] = {double(i), double(i + 1), double(i + 1), double(i)};
                const double vs[] = {double(j), double(j), double(j + 1), double(j + 1)};
                std::array<LocalVertex, 4> v;
                for (int k = 0; k < 4; ++k) {
                    const double u = us[k] / steps, w = vs[k] / steps;
                    const auto point = cubePoint(face, u, w);
                    v[k] = {point, glm::normalize(point), uvAt(int(f), glm::dvec2(u, w))};
                }
                for (int k : {0, 1, 2, 0, 2, 3}) out.push_back(v[k]);
            }
        }
    }
}

void appendCube(std::vector<LocalVertex>& out, atlas::Layout const& layout, int atlasRow, int steps) {
    appendCube(out, steps, [&](int face, glm::dvec2 local) { return atlasRow >= 0 ? atlas::uv(layout, face, atlasRow, local) : glm::vec2(0); });
}

// A square ring in its own xz plane, in blocks, tessellated finely enough to carry the planet's
// shadow. Single-sided; the blend pass draws both sides.
void appendRing(IndexedMesh& out, atlas::Layout const& layout, atlas::Cell cell, Ring const& ring, double planetHalf) {
    // Fine enough for a quarter of the planet near it; huge outer rings get coarser cells.
    const double step = std::max({planetHalf * 0.25, (ring.outer - ring.inner) / 12, ring.outer / 24, 1.0});
    const int along = std::clamp(int(ring.outer * 2 / step), 8, 48);
    const int across = std::clamp(int((ring.outer - ring.inner) / step), 2, 12);
    for (int side = 0; side < 4; ++side) {
        const auto turn = aboutY(glm::half_pi<double>() * side);
        const auto at = [&](int a, int b) {
            const double f = double(a) / across, r = ring.inner + (ring.outer - ring.inner) * f;
            const double s = double(b) / along * 2 - 1;
            return LocalVertex{turn * glm::dvec3(r, 0, r * s), {0, 1, 0}, atlas::uv(layout, cell, {f, 0.5})};
        };
        const auto base = std::uint32_t(out.vertices.size());
        for (int a = 0; a <= across; ++a)
            for (int b = 0; b <= along; ++b) out.vertices.push_back(at(a, b));
        const auto index = [&](int a, int b) { return base + std::uint32_t(a * (along + 1) + b); };
        for (int a = 0; a < across; ++a)
            for (int b = 0; b < along; ++b) {
                const std::array<std::uint32_t, 4> v{index(a, b), index(a, b + 1), index(a + 1, b + 1), index(a + 1, b)};
                for (int k : {0, 1, 2, 0, 2, 3}) out.indices.push_back(v[k]);
            }
    }
}

// The square our shader draws a ring's sheet on. Coordinates are whole sixteenths, so the texture
// coordinates are exact; the shader cuts the outline and the hole.
void appendSheet(IndexedMesh& out, Ring const& ring) {
    constexpr int steps = 16;
    const auto at = [&](int i) { return (double(i) / steps * 2 - 1) * ring.outer; };
    for (int j = 0; j <= steps; ++j)
        for (int i = 0; i <= steps; ++i) {
            const glm::dvec3 p(at(i), 0, at(j));
            out.vertices.push_back({p, {0, 1, 0}, rings::shaderUv(ring, p)});
        }
    for (int j = 0; j < steps; ++j)
        for (int i = 0; i < steps; ++i) {
            // Cells well inside the hole (its corners are cut a little) stay empty.
            const double farthest = std::max({std::abs(at(i)), std::abs(at(i + 1)), std::abs(at(j)), std::abs(at(j + 1))});
            if (farthest < ring.inner * 0.97) continue;
            const auto v = std::uint32_t(j * (steps + 1) + i);
            for (const std::uint32_t k : {v, v + steps + 1, v + steps + 2, v, v + steps + 2, v + 1}) out.indices.push_back(k);
        }
}

// A ring sheet's corner as the shader wants it, camera-relative and still in blocks.
struct SheetVertex {
    glm::dvec3 position;
    glm::dvec2 uv;
    double lit;
};
using SheetPolygon = std::vector<SheetVertex>;

// The part of a convex polygon where dot(plane, position) is at least `least`.
SheetPolygon beyond(SheetPolygon const& polygon, glm::dvec3 plane, double least, bool keep = true) {
    SheetPolygon out;
    for (std::size_t i = 0; i < polygon.size(); ++i) {
        const auto &a = polygon[i], &b = polygon[(i + 1) % polygon.size()];
        const double da = (glm::dot(plane, a.position) - least) * (keep ? 1 : -1), db = (glm::dot(plane, b.position) - least) * (keep ? 1 : -1);
        if (da >= 0) out.push_back(a);
        if ((da >= 0) != (db >= 0)) {
            const double t = da / (da - db);
            out.push_back({glm::mix(a.position, b.position, t), glm::mix(a.uv, b.uv, t), glm::mix(a.lit, b.lit, t)});
        }
    }
    return out;
}

// Adds a sheet's triangle at `scale`. What would fall before the near plane is cut into bands, each
// half as far away as the last and drawn at twice its scale: the same on screen, but past the
// plane. The shader learns each band's scale with its colour. Only what is in view (and a little
// more) is kept, as the nearest bands would otherwise reach far past the scene's bounds.
void appendSheetTriangle(std::vector<SceneVertex>& out, SheetPolygon triangle, CameraView const& view, double scale) {
    const auto toClip = glm::transpose(view.projection * view.view);
    const glm::dvec3 right(toClip[0]), up(toClip[1]), ahead(toClip[3]);
    for (const auto& side : {right, -right, up, -up}) triangle = beyond(triangle, ahead * 1.15 + side, 0);
    const double nearest = nearPlane(view);
    const auto add = [&](SheetPolygon const& polygon, double bandScale) {
        const int code = scaleCode(bandScale);
        if (code < 0) return;
        const auto vertex = [&](SheetVertex const& v) {
            return SceneVertex{glm::vec3(v.position * bandScale), glm::vec2(v.uv), rings::shaderColor(float(v.lit), code)};
        };
        for (std::size_t k = 2; k < polygon.size(); ++k)
            for (const auto corner : {std::size_t(0), k - 1, k}) out.push_back(vertex(polygon[corner]));
    };
    constexpr double closest = 0.25; // In blocks; nothing of the sheet is left there.
    double start = 1.5 * nearest / scale;
    for (; !triangle.empty(); start /= 2, scale *= 2) {
        add(beyond(triangle, ahead, start), scale);
        if (start < closest) break;
        triangle = beyond(triangle, ahead, start, false);
    }
}

// The accretion disc's square in shader units, x and z across [-volume, volume].
void appendDisc(std::vector<LocalVertex>& out, atlas::Layout const& layout, atlas::Cell cell, double volume) {
    constexpr int steps = 8;
    const auto at = [&](int i, int j) {
        const glm::dvec2 local(double(i) / steps, double(j) / steps);
        return LocalVertex{glm::dvec3((local.x * 2 - 1) * volume, 0, (local.y * 2 - 1) * volume), {0, 1, 0}, atlas::uv(layout, cell, local)};
    };
    for (int j = 0; j < steps; ++j)
        for (int i = 0; i < steps; ++i) {
            const std::array<LocalVertex, 4> v{at(i, j), at(i + 1, j), at(i + 1, j + 1), at(i, j + 1)};
            for (int k : {0, 1, 2, 0, 2, 3}) out.push_back(v[k]);
        }
}

// The galaxy and stars are baked into the backdrop texture (one atlas region per face). Tiny
// star quads 46 blocks out were distorted into slivers in game, consistent with
// reduced-precision vertex positions.
void appendSky(std::vector<SceneVertex>& out, atlas::Layout const& layout) {
    for (std::size_t f = 0; f < cubeFaces.size(); ++f) {
        const auto& face = cubeFaces[f];
        for (int j = 0; j < skyTiles; ++j) {
            for (int i = 0; i < skyTiles; ++i) {
                // Reversed winding (down before right): seen from inside.
                const double us[] = {double(i), double(i), double(i + 1), double(i + 1)};
                const double vs[] = {double(j), double(j + 1), double(j + 1), double(j)};
                std::array<glm::vec3, 4> p;
                std::array<glm::vec2, 4> uv;
                for (int k = 0; k < 4; ++k) {
                    const glm::dvec2 local(us[k] / skyTiles, vs[k] / skyTiles);
                    p[k] = glm::vec3(cubePoint(face, local.x, local.y) * skyHalfEdge);
                    uv[k] = atlas::skyUv(layout, int(f), local);
                }
                quad(out, p, uv, glm::vec4(1));
            }
        }
    }
}

StaticScene buildStatic(StarSystem const& system, atlas::Layout const& layout) {
    StaticScene s;
    s.white = atlas::uv(layout, layout.white, {0.5, 0.5});
    s.bodies.resize(system.bodies.size());
    for (std::size_t i = 0; i < system.bodies.size(); ++i) {
        const auto& body = system.bodies[i];
        auto& meshes = s.bodies[i];
        if (layout.surface[i] >= 0) appendCube(meshes.surface, layout, layout.surface[i], body.kind == BodyKind::Star ? 4 : 8);
        if (layout.night[i] >= 0) appendCube(meshes.night, layout, layout.night[i], 8);
        if (layout.clouds[i] >= 0) appendCube(meshes.clouds, layout, layout.clouds[i], 8);
        meshes.rings.resize(body.rings.size()), meshes.sheets.resize(body.rings.size());
        for (std::size_t r = 0; r < body.rings.size(); ++r) appendSheet(meshes.sheets[r], body.rings[r]);
        for (std::size_t r = 0; r < body.rings.size(); ++r) appendRing(meshes.rings[r], layout, layout.rings[i][r], body.rings[r], body.edge / 2);
        if (layout.disc[i].valid()) appendDisc(meshes.disc, layout, layout.disc[i], disc::volume(*body.accretion));
    }
    appendSky(s.sky, layout);
    appendCube(s.horizon, layout, -1, 2);
    for (auto& v : s.horizon) v.uv = s.white;
    appendCube(s.detail, 8, [](int face, glm::dvec2 local) { return detail::uv(face, local); });
    appendCube(s.clouds, 8, [](int face, glm::dvec2 local) { return clouds::shaderUv(face, local); });
    return s;
}

StaticScene const& staticScene(StarSystem const& system, atlas::Layout const& layout) {
    static std::mutex mutex;
    static std::map<std::string, std::unique_ptr<StaticScene>> scenes;
    std::scoped_lock lock(mutex);
    auto& scene = scenes[system.id + "#" + std::to_string(layout.rows)];
    if (!scene) scene = std::make_unique<StaticScene>(buildStatic(system, layout));
    return *scene;
}

// Where everything is at one moment.
struct Moment {
    double ticks;
    std::vector<glm::dvec3> centers;
    std::vector<glm::dmat3> rotations;
};

Moment at(StarSystem const& system, double ticks) {
    Moment m{ticks, {}, {}};
    for (std::size_t i = 0; i < system.bodies.size(); ++i) {
        m.centers.push_back(bodyCenter(system, i, ticks));
        m.rotations.push_back(bodyRotation(system, i, ticks));
    }
    return m;
}

double planetReach(Body const& body) {
    const double half = body.edge / 2;
    double extent = std::sqrt(3.0) * half * (body.atmosphere ? 1 + body.atmosphere->thickness : body.clouds ? cloudShell : 1);
    for (const auto& ring : body.rings)
        extent = std::max(extent, std::hypot(ring.outer * std::sqrt(2.0), ring.particles ? ring.particles->height : 0.0));
    return extent;
}

std::vector<double> scalesAt(StarSystem const& system, glm::dvec3 camera, Moment const& moment) {
    const std::size_t count = system.bodies.size();
    std::vector<std::pair<double, std::size_t>> items(count);
    for (std::size_t i = 0; i < count; ++i) items[i] = {glm::distance(moment.centers[i], camera), i};
    std::sort(items.begin(), items.end());

    // Walk outward. The nearest body keeps its true distance; each next one is pushed just behind
    // the previous one's far side. Its near side sits at center * (1 - reach / distance).
    std::vector<double> scales(count, 1.0);
    double far = 0;
    for (std::size_t k = 0; k < count; ++k) {
        const double distance = std::max(items[k].first, 1e-6);
        const double reach = objectReach(system, items[k].second) / distance;
        // Inside another body's bounds the slots cannot separate; clamp and accept overlap.
        const double center = k == 0 ? distance : far * slotGap / (1 - std::min(reach, 0.9));
        scales[items[k].second] = center / distance;
        far = center * (1 + reach);
    }
    for (auto& scale : scales) scale *= sceneRadius / std::max(far, 1e-9);
    return scales;
}

// ---- Shadows -----------------------------------------------------------------------------------
struct Occluder {
    glm::dvec3 center;
    glm::dmat3 rotation;
    double half;
};

double boxDistance(glm::dvec3 local, double half) {
    const auto q = glm::abs(local) - half;
    return glm::length(glm::max(q, 0.0)) + std::min(std::max({q.x, q.y, q.z}), 0.0);
}

// Bodies that can stand between a receiver (center, reach) and its light, with a margin for the penumbra.
std::vector<Occluder> occludersFor(StarSystem const& system, Moment const& moment, std::size_t receiver, glm::dvec3 light, double lightRadius) {
    std::vector<Occluder> result;
    const auto from = moment.centers[receiver];
    const double reach = system.bodies[receiver].edge / 2 * std::sqrt(3.0) * 1.1 +
                         (system.bodies[receiver].rings.empty() ? 0 : system.bodies[receiver].rings.back().outer * std::sqrt(2.0));
    const auto axis = light - from;
    const double length2 = glm::dot(axis, axis);
    if (length2 < 1e-9) return result;
    for (std::size_t o = 0; o < system.bodies.size(); ++o) {
        const auto& body = system.bodies[o];
        if (o == receiver || body.kind == BodyKind::Star) continue;
        const double half = body.kind == BodyKind::BlackHole && body.accretion ? disc::horizon * disc::unit(*body.accretion, body.edge) : body.edge / 2;
        const double radius = half * std::sqrt(3.0);
        const double t = glm::dot(moment.centers[o] - from, axis) / length2;
        if (t <= 0 || t >= 1) continue;
        const double miss = glm::distance(moment.centers[o], from + axis * t);
        if (miss > radius + reach * (1 - t) + lightRadius * t) continue;
        result.push_back({moment.centers[o], moment.rotations[o], half});
    }
    return result;
}

// Fraction of the light reaching a point, with a soft edge as wide as the light's disc seen
// from the point at each occluder's distance.
double sunlight(glm::dvec3 point, glm::dvec3 light, double lightRadius, std::vector<Occluder> const& occluders) {
    if (occluders.empty()) return 1;
    const auto toLight = light - point;
    const double distance = glm::length(toLight);
    if (distance < 1e-6) return 1;
    const auto direction = toLight / distance;
    double lit = 1;
    for (const auto& o : occluders) {
        const double s = glm::dot(o.center - point, direction);
        if (s <= 0 || s >= distance) continue;
        const double sdf = boxDistance(glm::transpose(o.rotation) * (point + direction * s - o.center), o.half);
        const double soft = std::max(lightRadius * s / distance, o.half * 0.02);
        lit *= smoothstep(-soft, soft, sdf);
    }
    return lit;
}

// Light left after crossing a planet's own rings on the way to the star.
double ringShade(glm::dvec3 point, glm::dvec3 light, glm::dvec3 center, Body const& body, std::vector<glm::dmat3> const& ringFrames,
                 std::vector<atlas::RingProfile> const& profiles) {
    double lit = 1;
    const auto direction = glm::normalize(light - point);
    for (std::size_t r = 0; r < body.rings.size() && r < profiles.size(); ++r) {
        const auto toLocal = glm::transpose(ringFrames[r]);
        const auto p = toLocal * (point - center), d = toLocal * direction;
        if (std::abs(d.y) < 1e-9) continue;
        const double t = -p.y / d.y;
        if (t <= 0) continue;
        const auto hit = p + d * t;
        const double radius = std::max(std::abs(hit.x), std::abs(hit.z));
        const auto& ring = body.rings[r];
        if (radius < ring.inner || radius > ring.outer) continue;
        lit *= 1 - ringShadow * profiles[r].at((radius - ring.inner) / (ring.outer - ring.inner)).a;
    }
    return lit;
}

// ---- Glow fans ---------------------------------------------------------------------------------
// A camera-centered fan around the direction to `center`, with vertices on a sphere of radius
// `sphere` (render units) so nearer bodies hide it. Rings sit where rays pass `misses` blocks
// from the center; inside `reach` they continue to the far side of the view.
template <class Shade>
void fan(std::vector<SceneVertex>& out, glm::dvec3 camera, glm::dvec3 center, std::vector<double> misses, double reach, double sphere,
         glm::vec2 uv, Shade&& shade) {
    const auto toCenter = center - camera;
    const double distance = glm::length(toCenter);
    if (distance < 1e-6) return;
    const auto d = toCenter / distance;
    const auto up = std::abs(d.y) < 0.99 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const auto right = glm::normalize(glm::cross(up, d));
    const auto down = glm::cross(d, right);

    std::vector<double> angles;
    const double limit = std::min(reach, distance);
    std::sort(misses.begin(), misses.end());
    for (const double miss : misses)
        if (miss < limit && (angles.empty() || std::asin(miss / distance) > angles.back() + 1e-9)) angles.push_back(std::asin(miss / distance));
    if (distance <= reach) {
        angles.push_back(glm::half_pi<double>());
        for (int k = 1; k <= 12; ++k) angles.push_back(glm::half_pi<double>() * (1 + k / 12.0));
    } else {
        angles.push_back(std::asin(reach / distance));
    }

    constexpr int spokes = 64;
    std::vector<SceneVertex> grid(angles.size() * spokes);
    for (std::size_t r = 0; r < angles.size(); ++r) {
        for (int k = 0; k < spokes; ++k) {
            const double phi = glm::two_pi<double>() * k / spokes;
            const auto ray = d * std::cos(angles[r]) + (right * std::cos(phi) + down * std::sin(phi)) * std::sin(angles[r]);
            grid[r * spokes + k] = {glm::vec3(ray * sphere), uv, glm::vec4(glm::vec3(glm::min(shade(ray), 1.0)), 1)};
        }
    }
    // Seen from the camera, (ring r, spoke k) -> (r + 1, k + 1) -> (r + 1, k) winds toward it.
    for (std::size_t r = 0; r + 1 < angles.size(); ++r) {
        for (int k = 0; k < spokes; ++k) {
            const auto& a = grid[r * spokes + k];
            const auto& b = grid[(r + 1) * spokes + k];
            const auto& c = grid[(r + 1) * spokes + (k + 1) % spokes];
            const auto& e = grid[r * spokes + (k + 1) % spokes];
            for (const auto* v : {&a, &c, &b, &a, &e, &c}) out.push_back(*v);
        }
    }
}

// Star glow, after the Cosmic Horizons star shader (star.fsh, CC BY-NC-SA 4.0, (c) GHO__ST). It
// shades by the distance s between the view ray and the star's box, in units where the box
// half-width is 0.185 and s is offset by 0.03; the glow ends at s = 0.5. Its bloom post pass is
// approximated by a wider soft term.
namespace glow {
constexpr double boxHalf = 0.185, offset = 0.03, end = 0.5;
constexpr double thickness = 0.07, intensity = 1.4; // Star defaults (luminosity in the data is unread).

double unit(double edge) { return edge / 2 / boxHalf; } // Blocks per shader unit.
double reach(double edge) { return (boxHalf * std::sqrt(3.0) + end - offset) * unit(edge); }

glm::dvec3 shade(double s, StarColors const& colors) {
    s = std::clamp(s, 0.0, end);
    double surface = std::max((1 - s * 6.5) / thickness - 7, 0.0);
    surface = surface * surface - 0.5;
    glm::dvec3 color = glm::clamp(glm::dvec3(surface) - (1.0 - colors.rim * intensity), 0.0, 1.1);
    color *= glm::mix(colors.core, colors.rim * 1.5, std::clamp(0.75 - surface * thickness, 0.0, 1.0));
    color *= glm::sqrt(color);
    const double reachOut = 9.5 - (1 - s * 6.5) / thickness;
    const auto bloom = colors.halo * std::clamp(reachOut, 0.0, 1.0) / (std::pow(std::max(reachOut, 0.0) + 1, 1.3) * 0.12) * (1 - s * 2);
    color = glm::max(color, bloom);
    color *= glm::sqrt(color);
    color += colors.halo * (0.5 * std::exp(-(s - offset) / 0.09) * (1 - s * 2)); // Stand-in for the bloom pass.
    return glm::min(color, 1.0);
}

// Distance from the ray origin + t * direction (t >= 0) to the box [-half, half]^3. The squared
// distance to a convex set is convex along the ray, so a golden-section search finds the minimum.
double rayBoxDistance(glm::dvec3 origin, glm::dvec3 direction, double half) {
    const auto at = [&](double t) { return glm::length(glm::max(glm::abs(origin + direction * t) - half, 0.0)); };
    double lo = 0, hi = std::max(0.0, -glm::dot(origin, direction)) + 2 * half;
    constexpr double ratio = 0.6180339887498949;
    double a = hi - ratio * (hi - lo), b = lo + ratio * (hi - lo), fa = at(a), fb = at(b);
    for (int i = 0; i < 20; ++i) {
        if (fa <= fb) hi = b, b = a, fb = fa, a = hi - ratio * (hi - lo), fa = at(a);
        else lo = a, a = b, fa = fb, b = lo + ratio * (hi - lo), fb = at(b);
    }
    return std::min({at(0), fa, fb});
}

// On a sphere through the star's center (inside its depth slot), so nearer bodies hide it and
// the star cube covers its middle. Rings are dense just outside the silhouette where the glow
// falls off fastest.
void append(std::vector<SceneVertex>& out, glm::dvec3 camera, Body const& star, glm::dvec3 center, glm::dmat3 const& rotation,
            StarColors const& colors, double scale, glm::vec2 uv) {
    const double h = star.edge / 2, glowReach = reach(star.edge);
    std::vector<double> misses;
    for (int k = 0; k < 4; ++k) misses.push_back(h * 0.9 * k / 4);
    for (int k = 0; k < 40; ++k) misses.push_back(h * (0.9 + 1.3 * std::pow(k / 40.0, 1.4)));
    for (int k = 0; k <= 16; ++k) misses.push_back(h * 2.2 + (glowReach - h * 2.2) * k / 16.0);
    const auto toLocal = glm::transpose(rotation);
    const auto origin = toLocal * (camera - center) / unit(star.edge);
    fan(out, camera, center, misses, glowReach, glm::distance(center, camera) * scale, uv,
        [&](glm::dvec3 ray) { return shade(rayBoxDistance(origin, toLocal * ray, boxHalf) + offset, colors); });
}
}

// ---- Black holes -------------------------------------------------------------------------------
// After view_disc.glsl and photon_ring.glsl: a bloom that fades out one shader unit from the
// center, and a thin photon ring just inside the horizon's edge.
void appendBlackHoleGlow(std::vector<SceneVertex>& out, glm::dvec3 camera, Body const& body, glm::dvec3 center, glm::dmat3 const& rotation,
                         DiscColors const& colors, double ticks, double scale, glm::vec2 uv) {
    const auto& accretion = *body.accretion;
    const double unit = disc::unit(accretion, body.edge);
    const double h = disc::horizon, ring = disc::photonRing;
    std::vector<double> misses;
    for (const double m : {0.0, 0.1, 0.2, 0.26, ring - 0.025 * h, ring - 0.0125 * h, ring - 0.004 * h, ring, ring + 0.003 * h, ring + 0.008 * h,
                           h - 0.01, h, h + 0.01})
        misses.push_back(m * unit);
    for (int k = 1; k <= 16; ++k) misses.push_back((h + (1.02 - h) * std::pow(k / 16.0, 1.5)) * unit);
    const auto toLocal = glm::transpose(rotation);
    const auto origin = toLocal * (camera - center) / unit;
    const double spinTravel = ticks / 20 * accretion.speed * 0.8;
    // In front of the horizon, so the opaque event horizon does not hide the ring.
    const double distance = glm::distance(center, camera);
    const double sphere = std::max(distance - h * unit * std::sqrt(3.0), distance * 0.5) * scale;
    fan(out, camera, center, misses, 1.02 * unit, sphere, uv, [&](glm::dvec3 ray) {
        const auto direction = toLocal * ray;
        const auto closest = origin + direction * std::max(-glm::dot(origin, direction), 0.0);
        const double metric = disc::super16(closest);
        if (metric >= h) {
            const double fall = std::max(1 - metric, 0.0);
            return colors.bloom * (1.12 * fall * fall * disc::bloomStrength);
        }
        const double soft = metric <= ring ? 0.025 * h : 0.008 * h;
        const double line = 1 - smoothstep(0, 1, std::clamp(std::abs(metric - ring) / soft, 0.0, 1.0));
        if (line <= 0) return glm::dvec3(0);
        const double plane = 1 - smoothstep(0, h * 0.6, std::abs(closest.y));
        const double wave = 0.75 + 0.25 * std::cos(std::atan2(closest.z, closest.x) * 3 - spinTravel);
        return glm::mix(colors.middle, colors.inner, plane) * (line * wave * 0.9);
    });
}

// The ray-traced view (BlackHoleView) goes at the near edge of the hole's depth slot: in front of
// its event horizon, behind any nearer body.
void requestHoleView(SpaceFrame& frame, StarSystem const& system, atlas::GeneratedAtlas const& art, Moment const& moment, std::size_t index,
                     glm::dvec3 camera, CameraView const& view, double ticks, double scale) {
    hole::Request request;
    request.body = &system.bodies[index];
    request.colors = art.discs[index];
    request.center = moment.centers[index], request.rotation = moment.rotations[index], request.camera = camera;
    request.viewProjection = view.projection * view.view;
    request.ticks = ticks;
    request.backdrop.art = &art;
    for (std::size_t s = 0; s < system.bodies.size(); ++s)
        if (system.bodies[s].kind == BodyKind::Star) request.backdrop.stars.push_back({moment.centers[s], system.bodies[s].edge / 2, art.stars[s].rim});
    frame.holeRequest = std::move(request);
    frame.holeScale = scale;
    frame.holeDepth = std::max((glm::distance(moment.centers[index], camera) - objectReach(system, index)) * scale, 0.3);
}

// ---- Lens flare --------------------------------------------------------------------------------
// After lens_flare.vsh / lens_flare.fsh (CC BY-NC-SA 4.0, (c) GHO__ST): per star a bloom around
// it and a red and a blue ghost across the screen center. Screen space is NDC * (aspect, 1) * 0.75.
// The fragment shader's work is evaluated per vertex on fine grids; the ghost sprites are sampled
// through per-vertex UVs.
namespace flare {
constexpr double bloomSize = 0.6, ghostSize = 0.725, moveExponent = 0.9, bloomExtent = 1.3;
constexpr double stepMin = 0.35, stepMax = 1.435, ghostTarget = 1.6225, ghostMinRadius = 0.23;

struct Screen {
    glm::dmat4 project, unproject;
    double aspect, depth;
    // A camera-relative point flareDistance blocks out along the ray through screen point s.
    glm::vec3 place(glm::dvec2 s) const {
        const glm::dvec2 ndc = s / 0.75 / glm::dvec2(aspect, 1);
        glm::dvec4 p = unproject * glm::dvec4(ndc, depth, 1);
        if (std::abs(p.w) < 1e-12) return glm::vec3(0);
        const glm::dvec3 point = glm::dvec3(p) / p.w;
        const double length = glm::length(point);
        return length < 1e-12 ? glm::vec3(0) : glm::vec3(point / length * flareDistance);
    }
};

// Fraction of the star's disc not hidden by bodies, from 13 rays.
double visibility(StarSystem const& system, Moment const& moment, glm::dvec3 camera, std::size_t star) {
    const auto center = moment.centers[star];
    const double radius = system.bodies[star].edge / 2;
    const auto d = glm::normalize(center - camera);
    const auto up = std::abs(d.y) < 0.99 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
    const auto right = glm::normalize(glm::cross(up, d)), down = glm::cross(d, right);
    int clear = 0, total = 0;
    for (int k = -1; k < 12; ++k) {
        const double angle = glm::two_pi<double>() * k / 12;
        const auto target = k < 0 ? center : center + (right * std::cos(angle) + down * std::sin(angle)) * (radius * (k % 2 ? 0.9 : 0.55));
        const auto ray = target - camera;
        const double length = glm::length(ray);
        const auto direction = ray / length;
        bool blocked = false;
        for (std::size_t o = 0; o < system.bodies.size() && !blocked; ++o) {
            const auto& body = system.bodies[o];
            if (body.kind == BodyKind::Star) continue;
            const double half = body.kind == BodyKind::BlackHole && body.accretion ? disc::horizon * disc::unit(*body.accretion, body.edge) : body.edge / 2;
            const auto toLocal = glm::transpose(moment.rotations[o]);
            const auto origin = toLocal * (camera - moment.centers[o]), dir = toLocal * direction;
            double enter = 0, exit = length;
            for (int axis = 0; axis < 3 && enter <= exit; ++axis) {
                if (std::abs(dir[axis]) < 1e-12) {
                    if (std::abs(origin[axis]) > half) exit = -1;
                    continue;
                }
                double a = (-half - origin[axis]) / dir[axis], b = (half - origin[axis]) / dir[axis];
                if (a > b) std::swap(a, b);
                enter = std::max(enter, a), exit = std::min(exit, b);
            }
            blocked = enter <= exit;
        }
        clear += !blocked, ++total;
    }
    return double(clear) / total;
}

double bloomCore(glm::dvec2 offset) {
    const double distance = glm::length(offset);
    double glow = 1 / (distance * 25 + 1);
    glow *= glow;
    return glow + glow * (std::sin(std::atan2(offset.y, offset.x) * 12 + 0.6672) * 0.1 + std::pow(distance, 0.1) * 0.1 + 0.8);
}

glm::vec3 finish(glm::dvec3 rgb) { return glm::vec3(glm::pow(glm::max(rgb, 0.0), glm::dvec3(1 / 1.2)) / 1.125); }

void appendBloom(std::vector<SceneVertex>& out, Screen const& screen, glm::dvec2 sun, glm::dvec3 color, double strength, glm::vec2 uv) {
    constexpr int spokes = 72;
    constexpr double radii[] = {0, 0.02, 0.05, 0.09, 0.14, 0.2, 0.28, 0.38, 0.5, 0.62, 0.74, 0.86, 1.0};
    constexpr int rings = int(std::size(radii));
    std::vector<SceneVertex> grid(std::size_t(rings) * spokes);
    for (int r = 0; r < rings; ++r)
        for (int k = 0; k < spokes; ++k) {
            const double phi = glm::two_pi<double>() * k / spokes;
            const glm::dvec2 local = radii[r] * glm::dvec2(std::cos(phi), std::sin(phi));
            const double fade = 1 - smoothstep(0.55, 1.0, radii[r]);
            const double value = bloomCore(local * bloomExtent) * fade * strength;
            grid[std::size_t(r) * spokes + k] = {screen.place(sun + local * bloomExtent * bloomSize), uv, glm::vec4(finish(color * value), 1)};
        }
    for (int r = 0; r + 1 < rings; ++r)
        for (int k = 0; k < spokes; ++k) {
            const auto& a = grid[std::size_t(r) * spokes + k];
            const auto& b = grid[std::size_t(r + 1) * spokes + k];
            const auto& c = grid[std::size_t(r + 1) * spokes + (k + 1) % spokes];
            const auto& e = grid[std::size_t(r) * spokes + (k + 1) % spokes];
            faceCamera(out, a, c, b), faceCamera(out, a, e, c);
        }
}

// sampleCell: the sprite covers point2D in [-1, 1]^2 and fades out over its outer 16%.
std::pair<glm::vec2, double> spriteUv(atlas::Layout const& layout, atlas::Cell cell, glm::dvec2 point) {
    const glm::dvec2 local = point * 0.5 + 0.5;
    const double fade = smoothstep(0, 0.16, std::min({local.x, local.y, 1 - local.x, 1 - local.y}));
    return {atlas::uv(layout, cell, glm::clamp(local, 0.0015, 1 - 0.0015)), fade};
}

// One ghost: how far it is pulled across the screen, its tint and its two sprites' weights.
struct Ghost {
    double spread;
    glm::dvec3 tint;
    double bigWeight, coreWeight, coreMix;
};
constexpr Ghost redGhost{0.30, {1, 0.5, 0}, 0.25, 0.06, 1.0}, blueGhost{0.40, {0, 0.5, 1}, 0.21, 0.06, 0.6};

void appendGhost(std::vector<SceneVertex>& out, atlas::Layout const& layout, Screen const& screen, glm::dvec2 sun, glm::dvec3 color, double strength,
                 Ghost const& ghost) {
    const double spread = ghost.spread;
    const double sunDistance = glm::length(sun);
    const glm::dvec2 away = sunDistance > 1e-6 ? -sun / sunDistance : glm::dvec2(0);
    const glm::dvec2 center = away * std::pow(spread * sunDistance, moveExponent);
    const double rawRadius = glm::length(center), radius = std::max(rawRadius, ghostMinRadius);
    const glm::dvec2 radial = rawRadius > ghostMinRadius ? center / radius : glm::dvec2(1, 0), tangent(-radial.y, radial.x);
    const double target = ghostTarget * (0.7 + spread);
    const double radialStep = std::clamp(target / (2 * radius), stepMin, stepMax), tangentStep = std::clamp(target / radius, stepMin, stepMax);
    constexpr int steps = 20;
    for (int layer = 0; layer < 2; ++layer) {
        std::vector<SceneVertex> grid(std::size_t(steps + 1) * (steps + 1));
        bool any = false;
        for (int j = 0; j <= steps; ++j)
            for (int i = 0; i <= steps; ++i) {
                const glm::dvec2 local(double(i) / steps * 2 - 1, double(j) / steps * 2 - 1);
                const glm::dvec2 uv = center + radial * (local.x * radialStep) + tangent * (local.y * tangentStep);
                const double edgeFade = 1 - smoothstep(0.85, 1.0, glm::length(local));
                const glm::dvec2 scaled = uv * glm::length(uv);
                const auto [texture, fade] = layer == 0 ? spriteUv(layout, layout.ghost, scaled + spread * sun)
                                                        : spriteUv(layout, layout.core, uv * 1.25 - scaled * 0.5 + 0.025 * sun);
                const double weight = (layer == 0 ? ghost.bigWeight * 0.65 : ghost.coreWeight * ghost.coreMix) * fade * edgeFade * strength;
                any = any || weight > 1e-4;
                grid[std::size_t(j) * (steps + 1) + i] = {screen.place(center + (uv - center) * ghostSize), texture,
                                                          glm::vec4(glm::vec3(ghost.tint * color * weight / 1.125), 1)};
            }
        if (!any) continue;
        for (int j = 0; j < steps; ++j)
            for (int i = 0; i < steps; ++i) {
                const auto at = [&](int x, int y) -> SceneVertex const& { return grid[std::size_t(y) * (steps + 1) + x]; };
                faceCamera(out, at(i, j), at(i + 1, j), at(i + 1, j + 1)), faceCamera(out, at(i, j), at(i + 1, j + 1), at(i, j + 1));
            }
    }
}

void append(std::vector<SceneVertex>& out, StarSystem const& system, atlas::GeneratedAtlas const& art, Moment const& moment, glm::dvec3 camera,
            CameraView const& view, glm::vec2 white) {
    Screen screen{view.projection * view.view, glm::inverse(view.projection * view.view), 1, 0};
    if (std::abs(view.projection[0][0]) < 1e-9) return;
    screen.aspect = std::abs(view.projection[1][1] / view.projection[0][0]);
    for (std::size_t s = 0; s < system.bodies.size(); ++s) {
        if (system.bodies[s].kind != BodyKind::Star) continue;
        // Any point along the star's direction projects to the same spot; one 100 blocks out keeps the numbers small.
        const glm::dvec4 clip = screen.project * glm::dvec4(glm::normalize(moment.centers[s] - camera) * 100.0, 1);
        if (clip.w <= 1e-9) continue;
        const glm::dvec3 ndc = glm::dvec3(clip) / clip.w;
        const double edgeFade = smoothstep(1.6, 0.9, std::max(std::abs(ndc.x), std::abs(ndc.y)));
        if (edgeFade <= 0) continue;
        const double seen = visibility(system, moment, camera, s);
        const double bloom = 2.5 * smoothstep(0.4, 0.85, seen) * edgeFade * 0.678;
        const double ghost = 1.3 * smoothstep(0.0, 0.45, seen) * edgeFade * 0.678;
        if (bloom <= 0 && ghost <= 0) continue;
        screen.depth = ndc.z;
        const glm::dvec2 sun = glm::dvec2(ndc) * glm::dvec2(screen.aspect, 1) * 0.75;
        const auto color = art.stars[s].rim;
        if (bloom > 0) appendBloom(out, screen, sun, color, bloom, white);
        if (ghost > 0) {
            appendGhost(out, art.layout, screen, sun, color, ghost, redGhost);
            appendGhost(out, art.layout, screen, sun, color, ghost, blueGhost);
        }
    }
}
}
}

double objectReach(StarSystem const& system, std::size_t index) {
    const auto& body = system.bodies[index];
    switch (body.kind) {
    // A star's glow sits on a sphere through its center, so the cube bounds it.
    case BodyKind::Star: return body.edge / 2 * std::sqrt(3.0);
    // The view through it is drawn on the far sides of its model cube.
    case BodyKind::BlackHole: return body.edge / 2 * std::sqrt(3.0);
    case BodyKind::Planet: break;
    }
    return planetReach(body);
}

std::vector<SceneVertex> holeQuad(hole::Image const& image, double depth) {
    std::vector<SceneVertex> out;
    if (!image.visible) return out;
    const auto corners = hole::quad(image, depth);
    std::array<glm::vec3, 4> p;
    for (std::size_t k = 0; k < 4; ++k) p[k] = glm::vec3(corners[k]);
    quad(out, p, {glm::vec2(0, 0), glm::vec2(1, 0), glm::vec2(1, 1), glm::vec2(0, 1)}, glm::vec4(1));
    return out;
}

double nearPlane(CameraView const& view) {
    const double z = view.projection[2][2], w = view.projection[3][2];
    return std::clamp(std::abs(std::abs(z) > 0.5 ? w / z : w / (z - 1)), 0.01, 0.2);
}

std::vector<double> objectScales(StarSystem const& system, glm::dvec3 camera, double ticks) { return scalesAt(system, camera, at(system, ticks)); }

void buildSpaceFrame(StarSystem const& system, atlas::GeneratedAtlas const& art, glm::dvec3 camera, double ticks, SpaceFrame& frame,
                     CameraView const* view, std::vector<std::size_t> const* detailed) {
    const auto& layout = art.layout;
    const auto& scene = staticScene(system, layout);
    const auto moment = at(system, ticks);
    const auto scales = scalesAt(system, camera, moment);
    const auto white = scene.white;
    frame.opaque.clear();
    frame.glow.clear();
    frame.haze.clear();
    frame.holeRequest.reset();
    frame.detailCandidates.clear();
    frame.details.clear();
    frame.layers.clear();
    frame.dust = 0;
    const auto place = [&](glm::dvec3 world, double scale) { return glm::vec3((world - camera) * scale); };
    frame.opaque.insert(frame.opaque.end(), scene.sky.begin(), scene.sky.end());

    // Per body: its light and the occluders between them, shared by every layer.
    struct Lit {
        glm::dvec3 light;
        double radius;
        std::vector<Occluder> occluders;
        std::vector<glm::dmat3> ringFrames;
    };
    std::vector<Lit> lit(system.bodies.size());
    for (std::size_t i = 0; i < system.bodies.size(); ++i) {
        const auto& body = system.bodies[i];
        if (body.kind != BodyKind::Planet) continue;
        auto& l = lit[i];
        l.light = body.light >= 0 ? moment.centers[std::size_t(body.light)] : moment.centers[i] + glm::dvec3(0, 1, 0);
        l.radius = body.light >= 0 ? system.bodies[std::size_t(body.light)].edge / 2 : 0;
        if (body.light >= 0) l.occluders = occludersFor(system, moment, i, l.light, l.radius);
        for (const auto& ring : body.rings) l.ringFrames.push_back(modelRotation(ring.rotation));
    }

    std::size_t nearestHole = system.bodies.size();
    for (std::size_t i = 0; i < system.bodies.size(); ++i)
        if (system.bodies[i].kind == BodyKind::BlackHole && system.bodies[i].accretion &&
            (nearestHole == system.bodies.size() || glm::distance(moment.centers[i], camera) < glm::distance(moment.centers[nearestHole], camera)))
            nearestHole = i;

    for (std::size_t i = 0; i < system.bodies.size(); ++i) {
        const auto& body = system.bodies[i];
        const auto& meshes = scene.bodies[i];
        const auto& rotation = moment.rotations[i];
        const auto center = moment.centers[i];
        const double half = body.edge / 2, scale = scales[i];
        if (body.kind == BodyKind::Star) {
            for (const auto& v : meshes.surface) frame.opaque.push_back({place(center + rotation * v.point * half, scale), v.uv, glm::vec4(1)});
            glow::append(frame.glow, camera, body, center, rotation, art.stars[i], scale, white);
            continue;
        }
        if (body.kind == BodyKind::BlackHole) {
            if (!body.accretion) continue;
            const double unit = disc::unit(*body.accretion, body.edge);
            const double horizon = disc::horizon * unit;
            // The shader draws the horizon itself, on the cube's far sides, which this would hide.
            if (!(view && view->shaderHole && i == nearestHole))
                for (const auto& v : scene.horizon) frame.opaque.push_back({place(center + rotation * v.point * horizon, scale), white, glm::vec4(0, 0, 0, 1)});
            if (view) {
                if (i == nearestHole) requestHoleView(frame, system, art, moment, i, camera, *view, ticks, scale);
                continue;
            }
            // Without a view: the disc turns as a whole; the shader's pattern turns inside a fixed square.
            const auto spun = rotation * aboutY(-disc::turned(*body.accretion, ticks));
            for (std::size_t t = 0; t + 2 < meshes.disc.size(); t += 3) {
                std::array<SceneVertex, 3> tri;
                for (int k = 0; k < 3; ++k) tri[k] = {place(center + spun * meshes.disc[t + k].point * unit, scale), meshes.disc[t + k].uv, glm::vec4(1)};
                faceCamera(frame.glow, tri[0], tri[1], tri[2]);
            }
            appendBlackHoleGlow(frame.glow, camera, body, center, rotation, art.discs[i], ticks, scale, white);
            continue;
        }

        const auto& l = lit[i];
        const auto toLight = glm::normalize(l.light - center);
        const auto& profiles = art.rings[i];
        const auto shadowAt = [&](glm::dvec3 world) {
            return sunlight(world, l.light, l.radius, l.occluders) * ringShade(world, l.light, center, body, l.ringFrames, profiles);
        };
        const double distance = glm::distance(center, camera);
        if (!body.albedo.empty() && body.edge > distance * detailKeep)
            frame.detailCandidates.push_back({i, body.edge / std::max(distance, 1e-9), toLight * rotation, (camera - center) * rotation / half});
        if (detailed && std::find(detailed->begin(), detailed->end(), i) != detailed->end()) {
            // The texture holds the lighting; vertices carry only what blocks the light on its way.
            auto& out = frame.details.emplace_back();
            out.body = i;
            for (const auto& v : scene.detail) {
                const auto world = center + rotation * v.point * half;
                const double day = wrapDiffuse(glm::dot(rotation * v.normal, toLight));
                const float shade = day > 0 ? float((0.04 + day * shadowAt(world)) / (0.04 + day)) : 1.0f;
                out.vertices.push_back({place(world, scale), v.uv, glm::vec4(shade, shade, shade, 1)});
            }
        } else {
            // Wrapped diffuse softens the terminator; ambient keeps the night side just readable.
            for (const auto& v : meshes.surface) {
                const auto world = center + rotation * v.point * half;
                const double day = wrapDiffuse(glm::dot(rotation * v.normal, toLight));
                const float light = float(0.04 + day * (day > 0 ? shadowAt(world) : 1)); // surface.fsh: ambient + diffuse.
                frame.opaque.push_back({place(world, scale), v.uv, glm::vec4(light, light, light, 1)});
            }
            // City lights glow where the surface is dark, on a shell just above it so they win the depth test.
            // Only triangles facing the camera: the far side would add light through the planet.
            for (std::size_t t = 0; t + 2 < meshes.night.size(); t += 3) {
                std::array<SceneVertex, 3> tri;
                for (int k = 0; k < 3; ++k) {
                    const auto& v = meshes.night[t + k];
                    const auto world = center + rotation * v.point * (half * 1.003);
                    double day = wrapDiffuse(glm::dot(rotation * v.normal, toLight));
                    if (day > 0) day *= shadowAt(world);
                    const float dark = float(0.9 * std::pow(1 - std::min(day, 1.0), 2.0));
                    tri[k] = {place(world, scale), v.uv, glm::vec4(dark, dark, dark, 1)};
                }
                if (facesCamera(tri[0], tri[1], tri[2])) frame.glow.insert(frame.glow.end(), tri.begin(), tri.end());
            }
        }
        // Ring dust: opaque, in the planet's depth slot.
        for (std::size_t r = 0; r < body.rings.size(); ++r) {
            if (!body.rings[r].particles || r >= profiles.size()) continue;
            const double clear = sunlight(camera, l.light, l.radius, l.occluders);
            frame.dust += dust::append(frame.opaque, {body.rings[r], profiles[r], layout, layout.particles[i], art.particles[i], center, camera,
                                                      l.ringFrames[r], l.light, half, ticks, scale, view}, clear);
        }
    }

    // Blended layers, farthest body first so nearer layers blend over farther ones. Within a body:
    // clouds, then atmosphere, then rings. Atmospheres depend on the view ray, so they are marched
    // every frame; grid density follows apparent size.
    std::vector<std::pair<double, std::size_t>> order;
    for (std::size_t i = 0; i < system.bodies.size(); ++i) {
        const auto& body = system.bodies[i];
        if (body.kind == BodyKind::Planet && (body.atmosphere || body.clouds || !body.rings.empty()))
            order.push_back({glm::distance(moment.centers[i], camera), i});
    }
    std::sort(order.begin(), order.end(), [](auto const& a, auto const& b) { return a.first > b.first; });
    for (const auto& [distance, index] : order) {
        const auto& body = system.bodies[index];
        const auto& meshes = scene.bodies[index];
        const auto& rotation = moment.rotations[index];
        const auto center = moment.centers[index];
        const auto& l = lit[index];
        const auto toLight = glm::normalize(l.light - center);
        const double half = body.edge / 2, scale = scales[index];
        const auto& profiles = art.rings[index];
        if (body.clouds && view && std::find(view->shaderClouds.begin(), view->shaderClouds.end(), index) != view->shaderClouds.end()) {
            SpaceFrame::ShaderLayer layer{SpaceFrame::ShaderLayer::Clouds, index, 0, frame.haze.size(), {}, {}};
            for (std::size_t t = 0; t + 2 < scene.clouds.size(); t += 3) {
                std::array<SceneVertex, 3> tri;
                for (int k = 0; k < 3; ++k) {
                    const auto& v = scene.clouds[t + k];
                    const auto world = center + rotation * v.point * (half * cloudShell);
                    double wrapped = wrapDiffuse(glm::dot(rotation * v.normal, toLight));
                    if (wrapped > 0) wrapped *= sunlight(world, l.light, l.radius, l.occluders) * ringShade(world, l.light, center, body, l.ringFrames, profiles);
                    tri[k] = {place(world, scale), v.uv, clouds::shaderColor(*body.clouds, ticks, float(0.05 + 0.8 * wrapped))};
                }
                if (facesCamera(tri[0], tri[1], tri[2])) layer.vertices.insert(layer.vertices.end(), tri.begin(), tri.end());
            }
            frame.layers.push_back(std::move(layer));
        } else if (body.clouds) {
            // cloud.fsh: (ambient + 0.8 * wrapped light) * colour; alpha = cover * max(wrapped, 0.8).
            for (std::size_t t = 0; t + 2 < meshes.clouds.size(); t += 3) {
                std::array<SceneVertex, 3> tri;
                for (int k = 0; k < 3; ++k) {
                    const auto& v = meshes.clouds[t + k];
                    const auto world = center + rotation * v.point * (half * cloudShell);
                    double wrapped = wrapDiffuse(glm::dot(rotation * v.normal, toLight));
                    if (wrapped > 0) wrapped *= sunlight(world, l.light, l.radius, l.occluders) * ringShade(world, l.light, center, body, l.ringFrames, profiles);
                    const float shade = float(0.05 + 0.8 * wrapped);
                    tri[k] = {place(world, scale), v.uv, glm::vec4(shade, shade, shade, float(std::max(wrapped, 0.8)))};
                }
                if (facesCamera(tri[0], tri[1], tri[2])) frame.haze.insert(frame.haze.end(), tri.begin(), tri.end());
            }
        }
        if (body.atmosphere) {
            const double apparent = body.edge / std::max(distance, 1.0);
            const int grid = apparent > 0.5 ? 14 : apparent > 0.15 ? 8 : 4;
            appendAtmosphere(frame.haze, body, center, rotation, l.light, camera, scale, grid, white);
        }
        std::vector<Occluder> self = l.occluders;
        self.push_back({center, rotation, half});
        for (std::size_t r = 0; r < body.rings.size(); ++r) {
            const auto& ringFrame = l.ringFrames[r];
            if (view && view->shaderRings && scaleCode(scale) >= 0 && r < profiles.size()) {
                SpaceFrame::ShaderLayer layer{SpaceFrame::ShaderLayer::Ring, index, r, frame.haze.size(),
                                              rings::shaderNumbers(body.rings[r], profiles[r], ringFrame, l.light - center, half), {}};
                const auto& mesh = meshes.sheets[r];
                std::vector<SheetVertex> shaded(mesh.vertices.size());
                for (std::size_t k = 0; k < mesh.vertices.size(); ++k) {
                    const auto world = center + ringFrame * mesh.vertices[k].point;
                    shaded[k] = {world - camera, glm::dvec2(mesh.vertices[k].uv), sunlight(world, l.light, l.radius, l.occluders)};
                }
                for (std::size_t k = 0; k < mesh.indices.size(); k += 3)
                    appendSheetTriangle(layer.vertices, {shaded[mesh.indices[k]], shaded[mesh.indices[k + 1]], shaded[mesh.indices[k + 2]]}, *view, scale);
                if (layer.vertices.empty()) continue; // Behind the camera.
                frame.layers.push_back(std::move(layer));
                continue;
            }
            const double facing = 0.15 + 0.85 * std::abs(glm::dot(ringFrame * glm::dvec3(0, 1, 0), toLight));
            const auto& mesh = meshes.rings[r];
            std::vector<SceneVertex> shaded(mesh.vertices.size());
            for (std::size_t k = 0; k < mesh.vertices.size(); ++k) {
                const auto world = center + ringFrame * mesh.vertices[k].point;
                const float light = float(facing * sunlight(world, l.light, l.radius, self));
                shaded[k] = {place(world, scale), mesh.vertices[k].uv, glm::vec4(light, light, light, 1)};
            }
            for (const auto index : mesh.indices) frame.haze.push_back(shaded[index]);
        }
    }

    if (view && view->flares) flare::append(frame.glow, system, art, moment, camera, *view, white);
}
}

namespace cosmos {
namespace {
// SkyRenderer.position: (0, 1, 0) rolled, pitched, then yawed, each angle its rotation plus the
// day's degrees times its speed.
glm::dvec3 skyDirection(SkyBody const& body, double dayDegrees) {
    const auto angle = glm::radians(body.orbitRotation + body.orbitSpeed * dayDegrees);
    const auto rotate = [](double radians, glm::dvec3 axis) { return glm::dmat3(glm::rotate(glm::dmat4(1), radians, axis)); };
    return rotate(angle.y, {0, 1, 0}) * rotate(angle.x, {1, 0, 0}) * rotate(angle.z, {0, 0, 1}) * glm::dvec3(0, 1, 0);
}

// SkyPhase.lightPosition: the light circles the body once every `phases` days, starting on the
// camera's side, in a plane tilted by the orbit's roll.
glm::dvec3 phaseLight(glm::dvec3 toBody, int phases, double rollDegrees, double dayTime) {
    const auto toCamera = -glm::normalize(toBody);
    const glm::dvec3 reference = std::abs(toCamera.y) > 0.99 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0);
    auto tangent = glm::normalize(glm::cross(toCamera, reference));
    tangent = glm::dmat3(glm::rotate(glm::dmat4(1), glm::radians(rollDegrees), toCamera)) * tangent;
    const double period = earthDay * phases;
    double time = std::fmod(dayTime, period);
    if (time < 0) time += period;
    const double angle = time / period * glm::two_pi<double>();
    return toCamera * std::cos(angle) + tangent * std::sin(angle);
}
}

float skyboxFade(SkyFade fade, double sunHeight) {
    constexpr double night = -0.28, day = 0.14; // NIGHT_SUN_HEIGHT, DAY_SUN_HEIGHT.
    const double t = std::clamp((sunHeight - night) / (day - night), 0.0, 1.0);
    const double brightness = 1 - t * t * (3 - 2 * t);
    return float(fade == SkyFade::Day ? brightness : fade == SkyFade::Night ? 1 - brightness : 1);
}

std::optional<glm::dvec3> planetSkySun(StarSystem const& system, PlanetSky const& sky, double dayDegrees) {
    for (const auto& entry : sky.bodies) {
        const int index = system.find(entry.object);
        if (index >= 0 && system.bodies[std::size_t(index)].kind == BodyKind::Star) return skyDirection(entry, dayDegrees);
    }
    return std::nullopt;
}

void buildPlanetSky(StarSystem const& system, atlas::GeneratedAtlas const& art, PlanetSkyView const& in, SpaceFrame& frame) {
    frame.opaque.clear();
    frame.glow.clear();
    frame.haze.clear();
    frame.layers.clear();
    frame.details.clear();
    frame.detailCandidates.clear();
    frame.holeRequest.reset();
    if (!in.sky) return;
    const auto& sky = *in.sky;
    const auto& layout = art.layout;
    const auto& scene = staticScene(system, layout);
    const auto white = scene.white;

    // The skybox, turned as SkyRenderer.renderSkybox turns it. The backdrop is built at skyHalfEdge.
    if (in.boxAlpha > 0.001f) {
        const auto turn = modelRotation(sky.boxRotation + sky.boxSpeed * in.dayDegrees);
        const float shrink = float(skyBoxHalfEdge / skyHalfEdge);
        for (const auto& v : scene.sky)
            frame.opaque.push_back({glm::vec3(turn * glm::dvec3(v.position)) * shrink, v.uv, glm::vec4(1, 1, 1, in.boxAlpha)});
    }

    const auto sun = planetSkySun(system, sky, in.dayDegrees).value_or(glm::normalize(glm::dvec3(-1, 1, 1)));
    // Farthest first, so nearer bodies cover farther ones (FAR_TO_NEAR).
    std::vector<SkyBody const*> ordered;
    for (const auto& entry : sky.bodies) ordered.push_back(&entry);
    std::stable_sort(ordered.begin(), ordered.end(), [](auto a, auto b) { return a->distance > b->distance; });

    for (const auto* entry : ordered) {
        const int found = system.find(entry->object);
        if (found < 0) continue;
        const auto i = std::size_t(found);
        const auto& body = system.bodies[i];
        if (body.kind == BodyKind::BlackHole) continue;
        const auto& meshes = scene.bodies[i];
        const bool star = body.kind == BodyKind::Star;
        // Cosmic Horizons: distance = orbit distance * 2 render distances, edge = scale * render
        // distance * (2 for stars, 1 for planets). Only the ratio matters here.
        const double ratio = entry->scale * (star ? 2 : 1) / (2 * std::max(entry->distance, 1e-3));
        const auto direction = skyDirection(*entry, in.dayDegrees);
        const auto center = direction * skyBodyDistance;
        const double edge = ratio * skyBodyDistance, half = edge / 2;
        const auto rotation = modelRotation(entry->rotation);

        if (star) {
            for (std::size_t t = 0; t + 2 < meshes.surface.size(); t += 3) {
                std::array<SceneVertex, 3> tri;
                for (int k = 0; k < 3; ++k) {
                    const auto& v = meshes.surface[t + k];
                    tri[k] = {glm::vec3(center + rotation * v.point * half), v.uv, glm::vec4(1)};
                }
                if (facesCamera(tri[0], tri[1], tri[2])) frame.haze.insert(frame.haze.end(), tri.begin(), tri.end());
            }
            if (i < art.stars.size()) {
                Body shown = body;
                shown.edge = edge;
                glow::append(frame.glow, glm::dvec3(0), shown, center, rotation, art.stars[i], 1, white);
            }
            continue;
        }

        const auto toLight = entry->phases > 0
            ? phaseLight(center, entry->phases, entry->orbitRotation.z + entry->orbitSpeed.z * in.dayDegrees, in.dayTime)
            : sun;
        // Rings behind the planet go first, the planet, then the rings in front of it.
        std::vector<SceneVertex> ringsBehind, ringsFront;
        for (std::size_t r = 0; r < body.rings.size() && r < meshes.rings.size(); ++r) {
            const auto ringFrame = modelRotation(body.rings[r].rotation);
            const double facing = 0.15 + 0.85 * std::abs(glm::dot(ringFrame * glm::dvec3(0, 1, 0), toLight));
            const auto& mesh = meshes.rings[r];
            const double toSky = edge / body.edge; // Ring sizes are in the body's own blocks.
            for (std::size_t k = 0; k + 2 < mesh.indices.size(); k += 3) {
                std::array<SceneVertex, 3> tri;
                glm::dvec3 middle{0};
                for (int c = 0; c < 3; ++c) {
                    const auto& v = mesh.vertices[mesh.indices[k + std::size_t(c)]];
                    const auto at = center + ringFrame * v.point * toSky;
                    middle += at / 3.0;
                    tri[c] = {glm::vec3(at), v.uv, glm::vec4(float(facing), float(facing), float(facing), 1)};
                }
                auto& side = glm::length(middle) > glm::length(center) ? ringsBehind : ringsFront;
                side.insert(side.end(), tri.begin(), tri.end());
            }
        }
        frame.haze.insert(frame.haze.end(), ringsBehind.begin(), ringsBehind.end());
        for (std::size_t t = 0; t + 2 < meshes.surface.size(); t += 3) {
            std::array<SceneVertex, 3> tri;
            for (int k = 0; k < 3; ++k) {
                const auto& v = meshes.surface[t + k];
                const float light = float(0.04 + wrapDiffuse(glm::dot(rotation * v.normal, toLight)));
                tri[k] = {glm::vec3(center + rotation * v.point * half), v.uv, glm::vec4(light, light, light, 1)};
            }
            if (facesCamera(tri[0], tri[1], tri[2])) frame.haze.insert(frame.haze.end(), tri.begin(), tri.end());
        }
        if (body.clouds) {
            for (std::size_t t = 0; t + 2 < meshes.clouds.size(); t += 3) {
                std::array<SceneVertex, 3> tri;
                for (int k = 0; k < 3; ++k) {
                    const auto& v = meshes.clouds[t + k];
                    const double wrapped = wrapDiffuse(glm::dot(rotation * v.normal, toLight));
                    const float shade = float(0.05 + 0.8 * wrapped);
                    tri[k] = {glm::vec3(center + rotation * v.point * (half * cloudShell)), v.uv,
                              glm::vec4(shade, shade, shade, float(std::max(wrapped, 0.8)))};
                }
                if (facesCamera(tri[0], tri[1], tri[2])) frame.haze.insert(frame.haze.end(), tri.begin(), tri.end());
            }
        }
        frame.haze.insert(frame.haze.end(), ringsFront.begin(), ringsFront.end());
    }
}
}
