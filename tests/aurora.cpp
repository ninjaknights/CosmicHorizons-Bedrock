// Draws our aurora ribbons beside Cosmic Horizons' own shader, worked out pixel by pixel
// (aurora_compare.png in the working directory: theirs on the left, ours on the right).
#include "AuroraReference.h"

#include <glm/geometric.hpp>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace cosmos;
using namespace auroratest;
namespace {
Picture ours(AuroraWeather const& colors, double seconds, Camera const& camera, std::size_t& size) {
    Picture out(W * H, dvec3(0));
    std::vector<SceneVertex> mesh;
    aurora::build(colors, seconds, 1, 1, mesh);
    size = mesh.size();
    const auto texture = aurora::rayTexture();
    for (std::size_t t = 0; t + 3 <= mesh.size(); t += 3) {
        dvec3 p[3];
        bool behind = false;
        for (int k = 0; k < 3; ++k) {
            const dvec3 v(mesh[t + k].position);
            const double z = glm::dot(v, camera.ahead);
            behind |= z < 1;
            p[k] = {W / 2.0 + glm::dot(v, camera.right) / z * camera.zoom, H / 2.0 - glm::dot(v, camera.up) / z * camera.zoom, 1 / z};
        }
        if (behind) continue;
        const double area = (p[1].x - p[0].x) * (p[2].y - p[0].y) - (p[2].x - p[0].x) * (p[1].y - p[0].y);
        if (std::abs(area) < 1e-9) continue;
        const int x0 = int(std::clamp(std::min({p[0].x, p[1].x, p[2].x}), 0.0, double(W))), x1 = int(std::clamp(std::max({p[0].x, p[1].x, p[2].x}), -1.0, W - 1.0));
        const int y0 = int(std::clamp(std::min({p[0].y, p[1].y, p[2].y}), 0.0, double(H))), y1 = int(std::clamp(std::max({p[0].y, p[1].y, p[2].y}), -1.0, H - 1.0));
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const double px = x + .5, py = y + .5;
                const double a = ((p[1].x - px) * (p[2].y - py) - (p[2].x - px) * (p[1].y - py)) / area, b = ((p[2].x - px) * (p[0].y - py) - (p[0].x - px) * (p[2].y - py)) / area, c = 1 - a - b;
                if (a < 0 || b < 0 || c < 0) continue;
                const double z = 1 / (a * p[0].z + b * p[1].z + c * p[2].z), wa = a * p[0].z * z, wb = b * p[1].z * z, wc = c * p[2].z * z;
                const dvec3 color = dvec3(mesh[t].color) * wa + dvec3(mesh[t + 1].color) * wb + dvec3(mesh[t + 2].color) * wc;
                const double u = mesh[t].uv.x * wa + mesh[t + 1].uv.x * wb + mesh[t + 2].uv.x * wc, v = mesh[t].uv.y * wa + mesh[t + 1].uv.y * wb + mesh[t + 2].uv.y * wc;
                const int tx = std::clamp(int(u * aurora::textureWidth), 0, aurora::textureWidth - 1), ty = std::clamp(int(v * aurora::textureHeight), 0, aurora::textureHeight - 1);
                const auto* texel = &texture[(std::size_t(ty) * aurora::textureWidth + tx) * 4];
                out[y * W + x] += color * dvec3(texel[0], texel[1], texel[2]) / 255.0;
            }
    }
    return out;
}
}

int main() {
    setUniverseRoot(COSMOS_ASSET_DIR "/universe");
    const AuroraWeather earth = [] {
        for (const auto& system : universe().systems)
            for (const auto& body : system.bodies)
                if (body.aurora && body.name == "Earth") return *body.aurora;
        return AuroraWeather{};
    }();
    struct View {
        double yaw, pitch, seconds;
    } views[] = {{.4, .8, 100}, {2.2, .5, 100}, {4.0, .35, 700}, {5.4, 1.1, 1500}};
    std::vector<unsigned char> sheet(std::size_t(W * 2) * (H * 4) * 3);
    double worst = 0;
    for (int v = 0; v < 4; ++v) {
        const Camera camera(views[v].yaw, views[v].pitch, 1.22);
        std::size_t size = 0;
        const auto theirs = reference(earth, views[v].seconds, camera), mine = ours(earth, views[v].seconds, camera, size);
        double sum = 0, off = 0, light = 0;
        for (int i = 0; i < W * H; ++i) {
            const auto a = glm::min(theirs[i], dvec3(1)), b = glm::min(mine[i], dvec3(1));
            sum += a.g, light += b.g, off += std::abs(a.g - b.g);
            for (int k = 0; k < 3; ++k) {
                const int row = v * H + i / W, column = i % W;
                sheet[(std::size_t(row) * W * 2 + column) * 3 + k] = (unsigned char)(std::min(a[k] + .015, 1.0) * 255);
                sheet[(std::size_t(row) * W * 2 + column + W) * 3 + k] = (unsigned char)(std::min(b[k] + .015, 1.0) * 255);
            }
        }
        std::printf("view %d: light %.4f against %.4f, off by %.1f%%, %zu vertices\n", v, light / (W * H), sum / (W * H), 100 * off / sum, size);
        worst = std::max(worst, off / sum);
    }
    stbi_write_png("aurora_compare.png", W * 2, H * 4, 3, sheet.data(), W * 2 * 3);
    return worst < 1 ? 0 : 1;
}
