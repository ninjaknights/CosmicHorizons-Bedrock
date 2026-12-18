// Port of the Cosmic Horizons black hole (CC BY-NC-SA 4.0, (c) GHO__ST):
// include/universe/black_hole/view_disc.glsl, horizon.glsl, photon_ring.glsl, accretion_disk.glsl
// (applyDiskPass) and background.glsl. The shader runs per pixel over the black hole's model cube;
// here the same maths runs per texel of an image laid over that cube's part of the screen.
#include "rendering/textures/BlackHoleView.h"
#include "rendering/meshes/CubeFaces.h"
#include "rendering/textures/AccretionDisc.h"

#include <algorithm>
#include <cmath>
#include <execution>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/matrix.hpp>
#include <numeric>

namespace cosmos::hole {
namespace {
constexpr double horizon = disc::horizon;
constexpr double horizon16 = [] {
    double h = horizon * horizon;
    h *= h, h *= h, h *= h;
    return h;
}();
// Lensing over which the image fades in, as 1 - cos(angle): about 0.4 to 3 milliradians.
constexpr double clearBend = 0.5 * 4e-4 * 4e-4, fullBend = 0.5 * 3e-3 * 3e-3;

double smoothstep(double edge0, double edge1, double x) {
    const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
    return t * t * (3 - 2 * t);
}

double sum16(glm::dvec3 p) {
    p *= p, p *= p, p *= p, p *= p;
    return p.x + p.y + p.z;
}

// rayBoxIntersect: entry distance, negative on a miss.
double boxEnter(glm::dvec3 origin, glm::dvec3 direction, glm::dvec3 half) {
    const auto inv = 1.0 / direction;
    const auto lo = (-half - origin) * inv, hi = (half - origin) * inv;
    const auto nearAxes = glm::min(lo, hi), farAxes = glm::max(lo, hi);
    const double enter = std::max({nearAxes.x, nearAxes.y, nearAxes.z}), exit = std::min({farAxes.x, farAxes.y, farAxes.z});
    if (exit >= enter && exit > 0) return std::max(enter, 0.0);
    return -1;
}

struct March {
    double metric;
    glm::dvec3 crossing, closest;
};

// marchToHorizon: the ray's closest approach in the super-16 metric, and where it first meets the horizon.
March marchToHorizon(glm::dvec3 origin, glm::dvec3 direction, double originSum16) {
    const double h16 = horizon16;
    const double tClosest = -glm::dot(origin, direction) / std::max(glm::dot(direction, direction), 1e-9);
    double low = tClosest - 4, high = tClosest + 4;
    const auto p15 = [](double x) {
        const double x2 = x * x, x4 = x2 * x2, x8 = x4 * x4;
        return x8 * x4 * x2 * x;
    };
    // The shader takes 10 steps; at the minimum the metric is flat, so 7 change it by far less than a texel.
    for (int i = 0; i < 7; ++i) {
        const double mid = 0.5 * (low + high);
        const auto p = origin + mid * direction;
        (direction.x * p15(p.x) + direction.y * p15(p.y) + direction.z * p15(p.z) < 0 ? low : high) = mid;
    }
    double tNearest = 0.5 * (low + high);
    tNearest = 0.5 * (tNearest + std::sqrt(tNearest * tNearest + 1e-10));
    March m;
    m.closest = origin + tNearest * direction;
    m.metric = disc::super16(m.closest);
    if (m.metric >= horizon) {
        m.crossing = m.closest;
        return m;
    }
    if (originSum16 <= h16) {
        m.crossing = origin;
        return m;
    }
    double outside = 0, inside = tNearest;
    for (int i = 0; i < 12; ++i) {
        const double mid = 0.5 * (outside + inside);
        (sum16(origin + mid * direction) > h16 ? outside : inside) = mid;
    }
    m.crossing = origin + inside * direction;
    return m;
}

glm::dvec3 photonRing(double metric, glm::dvec3 closest, DiscColors const& colors, double spinTravel) {
    const double ring = disc::photonRing;
    const double soft = metric <= ring ? horizon * 0.025 : horizon * 0.008;
    const double line = 1 - smoothstep(0, 1, std::clamp(std::abs(metric - ring) / soft, 0.0, 1.0));
    if (line <= 0) return glm::dvec3(0);
    const double plane = 1 - smoothstep(0, horizon * 0.6, std::abs(closest.y));
    const double wave = 0.75 + 0.25 * std::cos(std::atan2(closest.z, closest.x) * 3 - spinTravel);
    return glm::mix(colors.middle, colors.inner, plane) * (line * wave * 0.9);
}

// Per-trace constants, in the shader's space: the model cube spans [-volume, volume].
struct Setup {
    Request const& request;
    Accretion const& accretion;
    double volume, unit, spin, spinTravel, distance, cameraSum16;
    glm::dmat3 toLocal;
    glm::dvec3 cameraPos, toHole;
    bool insideHorizon;

    explicit Setup(Request const& r)
        : request(r), accretion(*r.body->accretion), volume(disc::volume(accretion)), unit(disc::unit(accretion, r.body->edge)),
          spin(disc::turned(accretion, r.ticks)), spinTravel(r.ticks / 20 * accretion.speed * 0.8), toLocal(glm::transpose(r.rotation)) {
        cameraPos = toLocal * (r.camera - r.center) / unit;
        distance = glm::length(cameraPos);
        cameraSum16 = sum16(cameraPos);
        toHole = distance > 1e-12 ? -cameraPos / distance : glm::dvec3(0, -1, 0);
        insideHorizon = cameraSum16 <= horizon16;
    }

    glm::dvec3 background(glm::dvec3 direction) const {
        const auto& backdrop = request.backdrop;
        glm::dvec3 color = backdrop.art ? skyColor(*backdrop.art, direction) : glm::dvec3(0);
        for (const auto& star : backdrop.stars) {
            const auto to = star.center - request.camera;
            const double along = glm::dot(to, direction);
            if (along <= 0) continue;
            const double miss = glm::length(to - direction * along);
            if (miss < star.radius) return star.color;
            // A little of the star's glow, so it does not end in a hard edge.
            const double fall = std::max(0.0, 1 - (miss - star.radius) / (star.radius * 2));
            color += star.color * (fall * fall * 0.5);
        }
        return color;
    }

    // The shader also writes a bloom target (fragBloom), but Cosmic Horizons has no pass that
    // reads it, so it is left out.
    glm::dvec4 shade(glm::dvec3 worldDirection) const {
        const auto view = glm::normalize(toLocal * worldDirection);
        const glm::dvec3 cube(volume), slab(volume, 1e-6, volume);
        // Only the model cube is drawn.
        if (boxEnter(cameraPos, view, cube) < 0) return glm::dvec4(0);
        if (insideHorizon) return {0, 0, 0, 1};
        const auto& colors = request.colors;

        // The super-16 norm is at least the Euclidean one / 3^(7/16), so a ray that stays this far
        // from the center never comes within metric 2: no lensing, no bloom, no photon ring.
        const double along = -glm::dot(cameraPos, view);
        const bool farPass = glm::length(cameraPos + view * along) > 2 * 1.6171;
        const auto march = farPass ? March{2, cameraPos, cameraPos} : marchToHorizon(cameraPos, view, cameraSum16);
        // resolveLensing: the view bends toward the hole the closer it passes; nothing past metric 2.
        double lens = 0;
        if (march.metric < 2) {
            const double inverse = (1 - march.metric / 2) / march.metric;
            lens = inverse * inverse;
        }
        const auto bent = glm::mix(view, toHole, lens / (1 + lens));
        const double fall = std::max(1 - march.metric, 0.0);
        const auto bloom = colors.bloom * (1.12 * fall * fall * disc::bloomStrength);

        // applyDiskPass: the disc on this side of the camera's distance from the hole.
        const double diskT = boxEnter(cameraPos, view, slab);
        if (diskT >= 0 && diskT <= distance && (lens < 5 || march.crossing.y * cameraPos.y <= 0)) {
            const auto hit = cameraPos + view * diskT;
            if (disc::super16(hit) > horizon) {
                const auto c = disc::pattern(glm::dvec2(hit.x, hit.z), accretion, colors, spin);
                if (c != glm::dvec3(0)) return glm::dvec4(c + bloom * 0.3, 1);
            }
        }
        if (lens > 5) {
            return glm::dvec4(photonRing(march.metric, march.closest, colors, spinTravel), 1);
        }
        // The far side of the disc, seen bent around the hole.
        const auto underOrigin = cameraPos + view * distance;
        const double underLength = glm::length(underOrigin);
        if (underLength > 1e-12) {
            const auto underDirection = glm::mix(view, -underOrigin / underLength, lens / 5);
            const double underT = boxEnter(underOrigin, underDirection, slab);
            if (underT > 0) {
                const auto hit = underOrigin + underDirection * underT;
                const auto c = disc::pattern(glm::dvec2(hit.x, hit.z), accretion, colors, spin);
                if (c != glm::dvec3(0)) return glm::dvec4(c + bloom * 0.3, 1);
            }
        }
        // Past metric 2 nothing bends and there is no bloom: the scene shows through unchanged.
        if (march.metric >= 2) return glm::dvec4(0);
        const auto bentUnit = glm::normalize(bent);
        const auto color = background(request.rotation * bentUnit) + bloom;
        // Where the view is hardly bent and there is no bloom, the scene behind shows through as it is.
        const double cover = std::max(smoothstep(clearBend, fullBend, 1 - glm::dot(bentUnit, view)), std::min(1.0, glm::length(bloom) * 40));
        return glm::dvec4(color, cover);
    }
};

}

glm::dvec3 skyColor(atlas::GeneratedAtlas const& art, glm::dvec3 direction) {
    if (art.pixels.empty()) return glm::dvec3(0);
    const auto a = glm::abs(direction);
    int face;
    if (a.x >= a.y && a.x >= a.z) face = direction.x > 0 ? 0 : 1;
    else if (a.y >= a.z) face = direction.y > 0 ? 2 : 3;
    else face = direction.z > 0 ? 4 : 5;
    const auto& f = cubeFaces[std::size_t(face)];
    const auto p = direction / std::max({a.x, a.y, a.z, 1e-12});
    const double u = std::clamp((glm::dot(p, f.right) + 1) / 2, 0.0, 1.0), v = std::clamp((glm::dot(p, f.down) + 1) / 2, 0.0, 1.0);
    const int left = atlas::skyFaceX(face), top = atlas::skyFaceY(art.layout, face);
    const double x = left + u * (atlas::skyFace - 1), y = top + v * (atlas::skyFace - 1);
    const int x0 = int(x), y0 = int(y);
    const int x1 = std::min(x0 + 1, left + atlas::skyFace - 1), y1 = std::min(y0 + 1, top + atlas::skyFace - 1);
    const double fx = x - x0, fy = y - y0;
    const auto texel = [&](int px, int py) {
        const auto* t = &art.pixels[(std::size_t(py) * atlas::width + std::size_t(px)) * 4];
        return glm::dvec3(t[0], t[1], t[2]) / 255.0;
    };
    return glm::mix(glm::mix(texel(x0, y0), texel(x1, y0), fx), glm::mix(texel(x0, y1), texel(x1, y1), fx), fy);
}

glm::dvec4 shade(Request const& request, glm::dvec3 direction) {
    if (!request.body || !request.body->accretion) return glm::dvec4(0);
    return Setup(request).shade(glm::normalize(direction));
}

Image trace(Request const& request) {
    Image out;
    if (!request.body || !request.body->accretion) return out;
    const Setup setup(request);
    const double half = setup.volume * setup.unit;
    // Look straight at the hole, not where the player looks: then turning the head changes nothing
    // in the image. Up close the hole fills the view, and only the player's own view is sharp enough.
    glm::dmat4 viewProjection = request.viewProjection;
    if (setup.distance > setup.volume * 2.2) {
        const auto toward = glm::normalize(request.center - request.camera);
        const auto up = std::abs(toward.y) < 0.9 ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
        const double reach = std::asin(std::sqrt(3.0) / 2.2) * 2; // The widest the cube can look from there.
        viewProjection = glm::perspective(std::min(reach, 2.6), 1.0, 0.05, 1000.0) * glm::lookAt(glm::dvec3(0), toward, up);
    }
    // The rectangle of that view the model cube covers, plus a margin; all of it if a corner is behind the camera.
    glm::dvec2 low(1e9), high(-1e9);
    bool behind = false;
    for (int k = 0; k < 8 && !behind; ++k) {
        const glm::dvec3 corner(k & 1 ? half : -half, k & 2 ? half : -half, k & 4 ? half : -half);
        const auto clip = viewProjection * glm::dvec4(request.center + request.rotation * corner - request.camera, 1);
        if (clip.w <= 1e-6) behind = true;
        else low = glm::min(low, glm::dvec2(clip) / clip.w), high = glm::max(high, glm::dvec2(clip) / clip.w);
    }
    const double edge = 1 + screenMargin;
    if (behind) low = glm::dvec2(-edge), high = glm::dvec2(edge);
    low = glm::max(low, glm::dvec2(-edge)), high = glm::min(high, glm::dvec2(edge));
    if (high.x <= low.x || high.y <= low.y) return out;

    const auto unproject = glm::inverse(viewProjection);
    const auto ray = [&](glm::dvec2 ndc) {
        const auto p = unproject * glm::dvec4(ndc, 0.5, 1);
        return glm::normalize(glm::dvec3(p) / p.w);
    };
    out.forward = ray({0, 0});
    out.corners = {ray({low.x, high.y}), ray({high.x, high.y}), ray({high.x, low.y}), ray({low.x, low.y})};
    // Texel centers lie evenly on the plane facing `forward`, as the screen does.
    std::array<glm::dvec3, 4> plane;
    for (std::size_t k = 0; k < 4; ++k) plane[k] = out.corners[k] / glm::dot(out.corners[k], out.forward);
    // Every other texel in both directions is traced first. The rest are traced only where the
    // traced texels around them differ (disc edges, the photon ring) and blended elsewhere, which
    // costs about a third of tracing them all.
    std::vector<glm::vec4> color(std::size_t(imageWidth) * imageHeight);
    const auto traceAt = [&](int column, int row) {
        const double v = (row + 0.5) / imageHeight, u = (column + 0.5) / imageWidth;
        const auto left = glm::mix(plane[0], plane[3], v), right = glm::mix(plane[1], plane[2], v);
        return glm::vec4(setup.shade(glm::normalize(glm::mix(left, right, u))));
    };
    std::array<int, imageHeight> rows;
    std::iota(rows.begin(), rows.end(), 0);
    std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int row) {
        if (row % 2) return;
        for (int column = 0; column < imageWidth; column += 2) color[std::size_t(row) * imageWidth + std::size_t(column)] = traceAt(column, row);
    });
    std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int row) {
        const int up = row - row % 2, down = row % 2 ? row + 1 : row;
        for (int column = row % 2 ? 0 : 1; column < imageWidth; column += row % 2 ? 1 : 2) {
            const int leftColumn = column - column % 2, rightColumn = column % 2 ? column + 1 : column;
            auto& out = color[std::size_t(row) * imageWidth + std::size_t(column)];
            if (down >= imageHeight || rightColumn >= imageWidth) {
                out = traceAt(column, row);
                continue;
            }
            const auto at = [&](int c, int r) { return color[std::size_t(r) * imageWidth + std::size_t(c)]; };
            const glm::vec4 corners[] = {at(leftColumn, up), at(rightColumn, up), at(leftColumn, down), at(rightColumn, down)};
            glm::vec4 low = corners[0], high = corners[0], sum(0);
            for (const auto& c : corners) low = glm::min(low, c), high = glm::max(high, c), sum += c;
            const auto spread = high - low;
            out = std::max({spread.r, spread.g, spread.b, spread.a}) < 6.0f / 255 ? sum / 4.0f : traceAt(column, row);
        }
    });
    out.pixels.assign(color.size() * 4, 0);
    for (std::size_t at = 0; at < color.size(); ++at)
        for (int i = 0; i < 4; ++i) out.pixels[at * 4 + std::size_t(i)] = std::uint8_t(std::clamp(color[at][i], 0.0f, 1.0f) * 255 + 0.5f);
    out.visible = true;
    return out;
}

std::array<glm::dvec3, 4> quad(Image const& image, double depth) {
    std::array<glm::dvec3, 4> corners;
    for (std::size_t k = 0; k < 4; ++k) corners[k] = image.corners[k] * (depth / std::max(glm::dot(image.corners[k], image.forward), 1e-3));
    return corners;
}
}
