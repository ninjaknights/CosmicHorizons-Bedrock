// Flies the Steel Ship without the game, and draws it (ship_*.png in the working directory).
#include "flight/GameCamera.h"

#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/matrix.hpp>
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

using namespace cosmos::flight;
namespace {
int failures = 0;
void check(bool good, char const* what) {
    std::printf("%s %s\n", good ? "ok  " : "FAIL", what);
    if (!good) ++failures;
}
Vec ahead(Ship const& s) { return s.rotation * Vec(0, 0, -1); }
Vec above(Ship const& s) { return s.rotation * Vec(0, 1, 0); }
std::vector<Box> nothing(Vec, Vec) { return {}; }
// Flat ground at y = 64 and a wall at z = -30.
std::vector<Box> ground(Vec low, Vec high) {
    std::vector<Box> out;
    if (low.y < 64) out.push_back({{low.x - 1, 0, low.z - 1}, {high.x + 1, 64, high.z + 1}});
    if (low.z < -30 && high.z > -31) out.push_back({{low.x - 1, 64, -31}, {high.x + 1, 4000, -30}});
    return out;
}
bool sane(Ship const& s) {
    return std::isfinite(s.position.x + s.position.y + s.position.z + s.rotation.w) && std::abs(glm::length(s.rotation) - 1) < 1e-6;
}

// ---- A small rasterizer ----
struct Image {
    int w, h;
    std::vector<glm::vec3> color;
    std::vector<float> depth;
    Image(int w, int h, glm::vec3 back) : w(w), h(h), color(w * h, back), depth(w * h, 1e9f) {}
};
struct Texture {
    int w = 0, h = 0;
    std::vector<unsigned char> texels;
    explicit Texture(std::string const& path) {
        int n;
        if (auto* data = stbi_load(path.c_str(), &w, &h, &n, 4)) texels.assign(data, data + w * h * 4), stbi_image_free(data);
    }
    glm::vec4 at(glm::vec2 uv) const {
        const int x = std::clamp(int(uv.x * float(w)), 0, w - 1), y = std::clamp(int(uv.y * float(h)), 0, h - 1);
        auto* p = &texels[(y * w + x) * 4];
        return glm::vec4(p[0], p[1], p[2], p[3]) / 255.f;
    }
};
void draw(Image& image, std::vector<cosmos::SceneVertex> const& mesh, Texture const* texture, float gain, bool add, glm::mat4 const& view) {
    const float scale = float(image.h) / 2 / std::tan(35 * 0.0174533f);
    for (std::size_t t = 0; t + 3 <= mesh.size(); t += 3) {
        glm::vec3 p[3];
        bool behind = false;
        for (int k = 0; k < 3; ++k) {
            const glm::vec3 v(view * glm::vec4(mesh[t + k].position, 1));
            behind |= v.z > -0.05f;
            p[k] = {image.w / 2.f + v.x / -v.z * scale, image.h / 2.f - v.y / -v.z * scale, 1 / -v.z};
        }
        if (behind) continue;
        const float area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[2].x - p[0].x) * (p[1].y - p[0].y);
        if (area >= 0) continue; // One side only: the mesh holds both.
        const int x0 = std::max(0, int(std::min({p[0].x, p[1].x, p[2].x}))), x1 = std::min(image.w - 1, int(std::max({p[0].x, p[1].x, p[2].x})));
        const int y0 = std::max(0, int(std::min({p[0].y, p[1].y, p[2].y}))), y1 = std::min(image.h - 1, int(std::max({p[0].y, p[1].y, p[2].y})));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const float px = x + .5f, py = y + .5f;
                const float a = ((p[1].x - px) * (p[2].y - py) - (p[2].x - px) * (p[1].y - py)) / area;
                const float b = ((p[2].x - px) * (p[0].y - py) - (p[0].x - px) * (p[2].y - py)) / area, c = 1 - a - b;
                if (a < 0 || b < 0 || c < 0) continue;
                const float inverse = a * p[0].z + b * p[1].z + c * p[2].z, depth = 1 / inverse;
                auto& z = image.depth[y * image.w + x];
                if (depth > z) continue;
                const float wa = a * p[0].z * depth, wb = b * p[1].z * depth, wc = c * p[2].z * depth;
                glm::vec4 color = mesh[t].color * wa + mesh[t + 1].color * wb + mesh[t + 2].color * wc;
                if (texture) {
                    const auto texel = texture->at(mesh[t].uv * wa + mesh[t + 1].uv * wb + mesh[t + 2].uv * wc);
                    if (texel.a < .5f) continue;
                    color *= texel;
                }
                auto& out = image.color[y * image.w + x];
                if (add) out += glm::vec3(color);
                else out = glm::vec3(color) * gain, z = depth;
            }
    }
}
void save(Image const& image, std::string const& name) {
    std::vector<unsigned char> out;
    for (auto c : image.color)
        for (int i = 0; i < 3; ++i) out.push_back((unsigned char)(std::clamp(c[i], 0.f, 1.f) * 255));
    stbi_write_png(name.c_str(), image.w, image.h, 3, out.data(), image.w * 3);
}
void picture(Model const& model, Pose const& pose, Vec camera, Vec target, std::string const& name, Vec up = {0, 1, 0}, glm::vec3 back = {.02f, .02f, .05f}) {
    static const Texture albedo(std::string(COSMOS_ASSET_DIR) + "/textures/ship/albedo.png"), lamps(std::string(COSMOS_ASSET_DIR) + "/textures/ship/emissive.png");
    ShipMesh mesh;
    buildShip(model, pose, {glm::normalize(Vec(.4, .8, .5)), false}, camera, camera, 1.234, mesh);
    const Vec z = glm::normalize(camera - target), x = glm::normalize(glm::cross(up, z)), y = glm::cross(z, x);
    const glm::mat4 view(glm::transpose(glm::dmat3(x, y, z)));
    Image image(960, 640, back);
    draw(image, mesh.hull, &albedo, float(hullGain), false, view);
    draw(image, mesh.lamps, &lamps, 1, true, view);
    draw(image, mesh.plume, nullptr, 1, true, view);
    save(image, name);
    std::printf("     %s: hull %zu, plume %zu vertices\n", name.c_str(), mesh.hull.size(), mesh.plume.size());
}
}

int main() {
    const auto model = loadModel(std::string(COSMOS_ASSET_DIR) + "/ship.json");
    check(model && model->parts.size() == 10 && model->pod >= 0, "model loads");
    if (!model) return 1;

    { // Space, full thrust, then boost, brake, turn around.
        Ship s;
        s.resetPose(true);
        World w{true, 0, std::nullopt, nothing};
        Stick stick;
        for (int i = 0; i < 400; ++i) s.step(w, axes({.throttle = true}, stick, true, false), true);
        std::printf("     speed %.3f landing %.2f ahead %.2f %.2f %.2f\n", glm::length(s.velocity), s.landing(), ahead(s).x, ahead(s).y, ahead(s).z);
        check(glm::length(s.velocity) > 1.5 && glm::length(s.velocity) < 4 && s.position.z < -100, "space: Space flies ahead");
        const double cruise = glm::length(s.velocity);
        picture(*model, s.pose(), s.position + Vec(5, 4, 9), s.position + Vec(0, 1, 0), "ship_cruise.png");
        for (int i = 0; i < 100; ++i) s.step(w, axes({.throttle = true, .sprint = true}, stick, true, false), true);
        std::printf("     boosted %.3f boost %.2f\n", glm::length(s.velocity), s.boost());
        check(glm::length(s.velocity) > cruise * 1.1, "space: Ctrl boosts");
        picture(*model, s.pose(), s.position + Vec(-6, 2, 8), s.position + Vec(0, 1, 2), "ship_boost.png");
        const Vec before = ahead(s);
        check(s.startTurn(w, true), "space: turn starts");
        for (int i = 0; i < 45; ++i) s.step(w, axes({}, stick, true, false), true);
        std::printf("     after turn dot %.3f speed %.2f\n", glm::dot(before, ahead(s)), glm::length(s.velocity));
        check(glm::dot(before, ahead(s)) < -0.98, "space: turned around");
        for (int i = 0; i < 400; ++i) s.step(w, axes({.brake = true}, stick, true, false), true);
        std::printf("     braked %.3f reverse %.2f\n", glm::length(s.velocity), s.reverse());
        picture(*model, s.pose(), s.position + s.rotation * Vec(5, 3, -9), s.position + Vec(0, 1, 0), "ship_reverse.png");
        // The mouse.
        Ship m;
        m.resetPose(true);
        for (int i = 0; i < 40; ++i) stick.look(0, -5), stick.advance(), m.step(w, axes({}, stick, true, false), true);
        std::printf("     mouse up: ahead.y %.2f pitch %.2f\n", ahead(m).y, stick.pitch());
        check(ahead(m).y > 0.2, "space: mouse up lifts the nose");
        Ship y;
        Stick none;
        y.resetPose(true);
        for (int i = 0; i < 20; ++i) y.step(w, axes({.right = true}, none, true, false), true);
        check(ahead(y).x > 0.2, "space: D turns right");
        Ship r;
        r.resetPose(true);
        Stick side;
        for (int i = 0; i < 15; ++i) side.look(5, 0), side.advance(), r.step(w, axes({}, side, true, false), true);
        std::printf("     mouse right: up.x %.2f\n", above(r).x);
        check(above(r).x > 0.2, "space: mouse right rolls right");
        check(sane(s) && sane(m) && sane(y) && sane(r), "space: finite");
    }
    { // On the ground: settles, lifts with Space, W moves forwards, the mouse turns, walls stop it.
        Ship s;
        s.position = {0.5, 70, 0.5};
        s.settle();
        s.resetPose(true);
        World w{false, 1, std::nullopt, ground};
        Stick stick;
        for (int i = 0; i < 200; ++i) s.step(w, axes({}, stick, false, true), true);
        std::printf("     rests at %.3f landing %.2f up %.3f\n", s.position.y, s.landing(), above(s).y);
        check(std::abs(s.position.y - 64) < 1.5 && s.landing() > 0.99, "ground: settles on the floor");
        picture(*model, s.pose(), s.position + Vec(6, 4, -7), s.position + Vec(0, 1, 0), "ship_landed.png", {0, 1, 0}, {.35f, .5f, .8f});
        const double floor = s.position.y;
        for (int i = 0; i < 60; ++i) s.step(w, axes({.throttle = true}, stick, false, true), true);
        std::printf("     lifted to %.2f v %.3f\n", s.position.y, s.velocity.y);
        check(s.position.y > floor + 5, "ground: Space lifts");
        for (int i = 0; i < 20; ++i) s.step(w, axes({.up = true, .throttle = true}, stick, false, true), true);
        std::printf("     W: z %.2f, ahead.y %.2f\n", s.position.z, ahead(s).y);
        check(s.position.z < 0.5 && ahead(s).y < -0.1, "ground: W tilts and moves ahead");
        Ship h = s;
        for (int i = 0; i < 20; ++i) stick.look(6, 0), stick.advance(), h.step(w, axes({.throttle = true}, stick, false, true), true);
        std::printf("     mouse right: ahead.x %.2f\n", ahead(h).x);
        check(ahead(h).x > 0.1, "ground: mouse right turns right");
        for (int i = 0; i < 300; ++i) s.step(w, axes({.up = true, .throttle = i % 2 == 0}, {}, false, true), true);
        std::printf("     wall: z %.2f y %.2f\n", s.position.z, s.position.y);
        check(s.position.z > -30, "ground: the wall stops it");
        Ship idle = h;
        for (int i = 0; i < 300; ++i) idle.step(w, {}, false);
        std::printf("     idle: y %.2f up %.3f\n", idle.position.y, above(idle).y);
        check(std::abs(idle.position.y - 64) < 1.6, "ground: an empty ship comes down");
        check(sane(s) && sane(h) && sane(idle), "ground: finite");
    }
    { // Down to a planet and back to space.
        Planet p{3, {1000, 0, 0}, glm::dmat3(1), 915, 1000};
        Ship s;
        s.position = p.center + Vec(0, p.approach() + 60, 0);
        s.rotation = glm::angleAxis(-1.2, Vec(1, 0, 0));
        s.resetPose(true);
        World w{true, 0, p, nothing};
        std::optional<Ship::Request> got;
        int ticks = 0;
        for (; ticks < 3000 && !got; ++ticks) {
            s.step(w, axes({.throttle = !s.engaged()}, {}, true, s.engaged()), true);
            got = s.takeRequest();
        }
        std::printf("     arrived after %d ticks at height %.1f, gear %.2f, up.y %.2f\n", ticks, s.position.y - p.center.y, s.landing(), above(s).y);
        check(got && got->planet == 3, "planet: coming down asks for its dimension");
        if (got) {
            s.arrive({0, 900, 0}, got->align, false);
            World air{false, .38, std::nullopt, ground};
            for (int i = 0; i < 2500; ++i) s.step(air, axes({}, {}, false, true), true);
            std::printf("     after landing: y %.2f up %.3f\n", s.position.y, above(s).y);
            check(std::abs(s.position.y - 64) < 1.6 && above(s).y > .99, "planet: lands upright");
            s.arrive(p.center + Vec(0, p.arrivalHeight(), 0), spaceAlignment({0, 1, 0}), true);
            bool again = false;
            for (int i = 0; i < 400; ++i) s.step(w, axes({.throttle = true}, {}, true, s.engaged()), true), again |= bool(s.takeRequest());
            std::printf("     left: height %.1f\n", s.position.y - p.center.y);
            check(!again && s.position.y - p.center.y > p.approach(), "planet: leaves without being pulled back");
        }
        check(sane(s), "planet: finite");
    }
    { // The camera.
        Ship s;
        s.position = {10, 20, 30};
        s.resetPose(true);
        ChaseCamera c;
        World w{true, 0, std::nullopt, nothing};
        ChaseCamera::Shot shot;
        for (int i = 0; i < 200; ++i) s.step(w, axes({.throttle = true}, {}, true, false), true), shot = c.update(s.pose(), View::Behind, 1, 0, 0);
        const Vec from = shot.position - s.position;
        std::printf("     camera %.2f %.2f %.2f fov +%.1f\n", from.x, from.y, from.z, shot.fov);
        check(from.z > 8 && from.z < 12 && shot.fov > 6 && shot.fov < 9, "camera: behind, wider at speed");
        picture(*model, s.pose(), shot.position, shot.pivot, "ship_chase.png");
        ChaseCamera inside;
        shot = inside.update(s.pose(), View::Cockpit, 1, 0, 0);
        check(glm::length(shot.position - s.position - Vec(0, 1.65, .2)) < 1e-6, "camera: the pilot's eyes");
        picture(*model, s.pose(), shot.position, shot.position + Vec(0, 0, -1), "ship_cockpit.png");
    }
    { // The game's camera, whichever way its axes count, third person and first.
        Ship s;
        s.position = {100, 70, -40};
        s.rotation = glm::normalize(glm::angleAxis(.7, Vec(0, 1, 0)) * glm::angleAxis(.5, Vec(1, 0, 0)) * glm::angleAxis(2.1, Vec(0, 0, 1)));
        s.resetPose(true);
        const Vec origin = s.position + Vec(0, 2, 0);
        for (const double hand : {1.0, -1.0})
            for (const double flip : {1.0, -1.0})
                for (const double back : {0.0, 4.0}) {
                    // The game's own: turned a little, stepped back.
                    const glm::dmat3 mine(glm::mat3_cast(glm::angleAxis(1.1, Vec(0, 1, 0)) * glm::angleAxis(-.4, Vec(1, 0, 0))));
                    const glm::dmat3 signs(Vec(hand, 0, 0), Vec(0, 1, 0), Vec(0, 0, flip));
                    const glm::dmat4 before = glm::dmat4(signs * glm::transpose(mine)) * glm::translate(glm::dmat4(1), -(mine * Vec(0, 0, back)));
                    glm::dmat4 projection = glm::perspective(1.2, 1.6, .05, 500.);
                    if (flip < 0) projection[2] = -projection[2];
                    ChaseCamera camera;
                    auto shot = camera.update(s.pose(), View::Behind, 1, 0, 0);
                    double up = 1;
                    const auto made = gameView(before, projection, shot, origin, up);
                    if (!made) {
                        check(false, "game camera: understood");
                        continue;
                    }
                    const auto seen = [&](Vec world) {
                        const auto c = made->projection * made->view * glm::dvec4(world - origin, 1);
                        return glm::dvec3(Vec(c) / c.w * (c.w > 0 ? 1.0 : 1e9));
                    };
                    const auto centre = seen(shot.position + ahead(s) * 20.0), high = seen(shot.position + ahead(s) * 20.0 + above(s)),
                               right = seen(shot.position + ahead(s) * 20.0 + s.rotation * Vec(1, 0, 0));
                    // The game's own picture of "right" for comparison.
                    const auto own = projection * before * glm::dvec4(mine * Vec(1, 0, back - 20), 1);
                    check(std::abs(centre.x) < 1e-6 && std::abs(centre.y) < 1e-6 && high.y > 0.02 && right.x * own.x > 0.02 * std::abs(own.x),
                          "game camera: looks along the ship, turned with it");
                    check(std::abs(glm::length(made->step) - back) < 1e-6, "game camera: step back");
                    // Its frustum follows.
                    const auto planes = [](glm::dmat4 const& clip) {
                        FrustumData out{};
                        const auto row = [&](int r) { return glm::dvec4(clip[0][r], clip[1][r], clip[2][r], clip[3][r]); };
                        for (int p = 0; p < 6; ++p) {
                            auto plane = row(3) + row(p / 2) * (p % 2 ? 1.0 : -1.0);
                            plane /= glm::length(Vec(plane));
                            for (int i = 0; i < 4; ++i) out[p * 4 + i] = float(plane[i]);
                        }
                        for (int c = 0; c < 8; ++c) {
                            const auto at = glm::inverse(clip) * glm::dvec4(c & 1 ? 1 : -1, c & 2 ? 1 : -1, c & 4 ? 1 : -1, 1);
                            for (int i = 0; i < 3; ++i) out[24 + c * 3 + i] = float(at[i] / at.w);
                        }
                        return out;
                    };
                    const auto a = projection * before, b = made->projection * made->view;
                    const auto old = planes(a), want = planes(b), got = moved(old, a, b);
                    double off = 0;
                    for (int i = 0; i < 48; ++i) off = std::max(off, double(std::abs(want[i] - got[i])) / std::max(1.0, double(std::abs(want[i]))));
                    check(planesMatch(old, a) && !planesMatch(old, b) && off < 0.02, "game camera: frustum follows");
                }
        // The rider: drawn upright somewhere near, facing north.
        const Vec feet = s.position + Vec(.3, .4, -.2);
        const auto move = riderTransform(s.pose(), origin, feet);
        const auto put = [&](Vec world) { return Vec(move * glm::dvec4(world - origin, 1)) + origin; };
        const Vec eye = put(feet + Vec(0, riderEye, 0)), want = s.position + s.rotation * (seat + Vec(0, riderEye, 0));
        check(glm::distance(put(feet), s.position + s.rotation * seat) < 1e-9 && glm::distance(eye, want) < 1e-9 &&
                  glm::distance(put(feet + Vec(0, 0, -1)) - put(feet), ahead(s)) < 1e-9, "rider: on the seat, facing the nose");
    }
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures != 0;
}
