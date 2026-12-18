// Port of the Cosmic Horizons black hole shader (CC BY-NC-SA 4.0, (c) GHO__ST):
// include/universe/black_hole/view_disc.glsl, horizon.glsl, photon_ring.glsl, accretion_disk.glsl
// and background.glsl. Like the original it runs per pixel over the black hole's model cube.
// The same maths in C++ is BlackHoleView.cpp; tests/shader.cpp compares the two. The texture
// (HoleTexture.h) holds six sky faces of FACE texels, four side by side, then two, and the numbers.
#define FACE 512

static const float HORIZON = 0.365487995263;
static const float PHOTON_RING = HORIZON * 0.85;
static const float BLOOM_STRENGTH = 0.35;
static const float PI = 3.14159265358979;

float max3(float3 p) { return max(p.x, max(p.y, p.z)); }
// (x^16 + y^16 + z^16)^(1/16): a cube with softly rounded edges. Scaled so nothing overflows.
float super16(float3 p) {
    p = abs(p);
    float m = max(max3(p), 1e-12);
    p /= m;
    p *= p; p *= p; p *= p; p *= p;
    return m * sqrt(sqrt(sqrt(sqrt(p.x + p.y + p.z))));
}

// rayBoxIntersect: entry distance, negative on a miss, 0 inside.
float boxEnter(float3 origin, float3 direction, float3 halfSize) {
    float3 inv = 1 / (direction + float3(abs(direction) < 1e-12) * 1e-12);
    float3 lo = (-halfSize - origin) * inv, hi = (halfSize - origin) * inv;
    float3 nearest = min(lo, hi), farthest = max(lo, hi);
    float enter = max(nearest.x, max(nearest.y, nearest.z)), leave = min(farthest.x, min(farthest.y, farthest.z));
    return leave < max(enter, 0) ? -1 : max(enter, 0);
}

// ---- Accretion disc (accretion_disk.glsl) --------------------------------------------------------
struct Disc {
    float scale, twist, spin;
    float3 inner, middle, outer;
};
float hash(float cell) { return frac(cell * cell * 3.2); }
float valueNoise(float2 p) {
    float2 cell = floor(p), w = p - cell;
    w *= w * (3 - 2 * w);
    float base = cell.x + cell.y * 37.4;
    return lerp(lerp(hash(base), hash(base + 1), w.x), lerp(hash(base + 37.4), hash(base + 38.4), w.x), w.y) * 2 - 1;
}
float3 pattern(float2 position, Disc disc) {
    // Pixel art: snapped to a 0.02 grid at half scale, then measured with the super-16 norm.
    float2 p = round(position * 50) / 100;
    float flat2 = length(p);
    if (flat2 < 1e-6) return 0;
    p = p / flat2 * super16(float3(p, 0));
    float r = length(p);
    float radial = (r - 0.12) / (1 - 0.12) / disc.scale;
    float turn = disc.spin - r * disc.twist;
    float angle = turn - PI * floor(turn / PI);
    float s, c;
    sincos(angle, s, c);
    radial += valueNoise(float2(c * p.x + s * p.y, -s * p.x + c * p.y) * 15) * 0.35 + 0.2;
    radial = max(radial, 0);
    if (radial > 1) return 0;
    float3 band = lerp(disc.inner, disc.outer, round(radial));
    return lerp(band, disc.middle, 1 - abs(radial * 2 - 1));
}

// ---- What lies behind (background.glsl) ----------------------------------------------------------
// The original bends what is already on screen. That cannot be read here, so bent rays look up the
// same sky the scene is drawn from, and the system's stars.
float3 sky(float3 d) {
    float3 a = abs(d);
    int face;
    float2 p;
    if (a.x >= a.y && a.x >= a.z) { face = d.x > 0 ? 0 : 1; p = float2(d.x > 0 ? d.z : -d.z, -d.y) / a.x; }
    else if (a.y >= a.z) { face = d.y > 0 ? 2 : 3; p = float2(d.x, d.y > 0 ? -d.z : d.z) / a.y; }
    else { face = d.z > 0 ? 4 : 5; p = float2(d.z > 0 ? -d.x : d.x, -d.y) / a.z; }
    float2 at = saturate((p + 1) / 2) * (FACE - 1);
    int2 t0 = int2(at), t1 = min(t0 + 1, FACE - 1);
    float2 w = at - t0;
    int2 corner = int2(face & 3, face >> 2) * FACE;
    float3 top = lerp(matTexture.Load(int3(corner + t0, 0)).rgb, matTexture.Load(int3(corner + int2(t1.x, t0.y), 0)).rgb, w.x);
    float3 bottom = lerp(matTexture.Load(int3(corner + int2(t0.x, t1.y), 0)).rgb, matTexture.Load(int3(corner + t1, 0)).rgb, w.x);
    return lerp(top, bottom, w.y);
}

float4 blackHole(Input i) {
    // Corners carry exact 0 or 1 texture coordinates and constant colours, so the point on the
    // model cube is exact. Colour: face and scale (13 bits), then the disc's turn (16 bits).
    uint4 code = colorBytes(i);
    int face = code.r >> 5;
    float scale = decodeScale(code.r & 31, code.g);
    float spin = (code.b << 8 | code.a) / 65536.0 * 2 * PI;

    float3x3 toLocal = float3x3(number3(0), number3(3), number3(6));
    float volume = number(9);
    Disc disc;
    disc.scale = number(10), disc.twist = number(11), disc.spin = spin;
    disc.inner = number3(12), disc.middle = number3(15), disc.outer = number3(18);
    float3 bloomColor = number3(21);

    float2 uv = saturate(i.uv) * 2 - 1;
    float3 onCube;
    if (face == 0) onCube = float3(1, -uv.y, uv.x);
    else if (face == 1) onCube = float3(-1, -uv.y, -uv.x);
    else if (face == 2) onCube = float3(uv.x, 1, -uv.y);
    else if (face == 3) onCube = float3(uv.x, -1, uv.y);
    else if (face == 4) onCube = float3(-uv.x, -uv.y, 1);
    else onCube = float3(uv.x, -uv.y, -1);

    // cameraPos and viewDirection of black_hole.fsh, in units where the cube spans [-volume, volume].
    float3 ray = mul(toLocal, i.world) / scale;
    float3 camera = onCube * volume - ray;
    float3 view = normalize(ray);
    float away = length(camera);
    float3 toHole = away > 1e-6 ? -camera / away : float3(0, -1, 0);
    if (super16(camera) <= HORIZON) return float4(0, 0, 0, 1);

    // marchToHorizon: the closest approach in the super-16 metric, and where the ray meets the horizon.
    float tClosest = -dot(camera, view);
    float metric = 2;
    float3 closest = camera, crossing = camera;
    if (length(camera + view * tClosest) <= 2 * 1.6171) {
        // Stepping from the middle of the ray keeps distant cameras precise.
        float3 middle = camera + view * tClosest;
        float low = -4, high = 4;
        [loop] for (int k = 0; k < 10; ++k) {
            float mid = 0.5 * (low + high);
            float3 p = middle + mid * view, p2 = p * p, p4 = p2 * p2, p8 = p4 * p4;
            if (dot(view, p8 * p4 * p2 * p) < 0) low = mid; else high = mid;
        }
        float tNearest = tClosest + 0.5 * (low + high);
        tNearest = 0.5 * (tNearest + sqrt(tNearest * tNearest + 1e-10));
        closest = middle + (tNearest - tClosest) * view;
        metric = super16(closest);
        crossing = closest;
        if (metric < HORIZON) {
            float outside = max(-tClosest, tNearest - tClosest - 4), inside = tNearest - tClosest;
            [loop] for (int j = 0; j < 14; ++j) {
                float mid = 0.5 * (outside + inside);
                if (super16(middle + mid * view) > HORIZON) outside = mid; else inside = mid;
            }
            crossing = middle + inside * view;
        }
    }

    // resolveLensing: the view bends toward the hole the closer it passes; nothing past metric 2.
    float lens = 0;
    if (metric < 2) {
        float inverse = (1 - metric / 2) / metric;
        lens = inverse * inverse;
    }
    float fall = max(1 - metric, 0);
    float3 bloom = bloomColor * (1.12 * fall * fall * BLOOM_STRENGTH);
    float3 slab = float3(volume, 1e-6, volume);

    // applyDiskPass: the disc on this side of the hole.
    float diskT = boxEnter(camera, view, slab);
    if (diskT >= 0 && diskT <= away && (lens < 5 || crossing.y * camera.y <= 0)) {
        float3 hit = camera + view * diskT;
        if (super16(hit) > HORIZON) {
            float3 c = pattern(hit.xz, disc);
            if (any(c != 0)) return float4(c + bloom * 0.3, 1);
        }
    }
    if (lens > 5) {
        // The photon ring, a thin line just inside the shadow's edge.
        float soft = HORIZON * (metric <= PHOTON_RING ? 0.025 : 0.008);
        float along = 1 - smoothstep(0, 1, saturate(abs(metric - PHOTON_RING) / soft));
        float plane = 1 - smoothstep(0, HORIZON * 0.6, abs(closest.y));
        float wave = 0.75 + 0.25 * cos(atan2(closest.z, closest.x) * 3 - spin);
        return float4(lerp(disc.middle, disc.inner, plane) * (along * wave * 0.9), 1);
    }
    // The far side of the disc, seen bent around the hole.
    float3 under = camera + view * away;
    float underLength = length(under);
    if (underLength > 1e-6) {
        float3 bend = lerp(view, -under / underLength, lens / 5);
        float underT = boxEnter(under, bend, slab);
        if (underT > 0) {
            float3 hit = under + bend * underT;
            float3 c = pattern(hit.xz, disc);
            if (any(c != 0)) return float4(c + bloom * 0.3, 1);
        }
    }
    // Past metric 2 nothing bends and there is no bloom: the scene shows through unchanged.
    if (metric >= 2) return 0;

    float3 bent = normalize(lerp(view, toHole, lens / (1 + lens)));
    float3 color = sky(mul(bent, toLocal));
    int stars = int(number(24));
    [loop] for (int n = 0; n < stars; ++n) {
        float3 to = number3(25 + n * 7) - camera;
        float radius = number(28 + n * 7), along = dot(to, bent);
        if (along <= 0) continue;
        float miss = length(to - bent * along);
        float3 starColor = number3(29 + n * 7);
        if (miss < radius) { color = starColor; break; }
        float glow = max(0, 1 - (miss - radius) / (radius * 2));
        color += starColor * (glow * glow * 0.5);
    }
    // Where the view is hardly bent and there is no bloom, the scene behind shows through as it is.
    // |bent - view|^2 / 2 is 1 - cos(angle) without losing the small angles to rounding.
    float3 turn = bent - view;
    float cover = max(smoothstep(8e-8, 4.5e-6, dot(turn, turn) / 2), min(1, length(bloom) * 40));
    return float4(color + bloom, cover);
}
