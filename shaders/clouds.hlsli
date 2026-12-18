// Port of the Cosmic Horizons cloud layer (CC BY-NC-SA 4.0, (c) GHO__ST):
// core/universe/planet/cloud/cloud.fsh and include/universe/planet/cloud/{atlas,baked_density,
// params}.glsl. The cloud field is baked once (CloudTexture.h): the three colour channels are three
// keyframes of the morph, on 3 x 2 cube faces. Here the field is turned by the planet's cloud spin
// and faded from keyframe to keyframe, so the clouds drift and change shape.
// A coarser bake, for planets far away, sits beside it.
#define CLOUD_FACE 512
#define CLOUD_FAR_FACE 128
#define CLOUD_FAR_X 1536
#define CLOUD_GUTTER 2.0
static const float KEYFRAME_MEAN = 0.488;
static const float QUARTER_PI = 0.78539816339745;

float3 cloudKeyframes(float3 direction, bool distant) {
    float3 a = abs(direction);
    int face;
    float2 st;
    if (a.x >= a.y && a.x >= a.z) { face = direction.x > 0 ? 0 : 1; st = direction.zy / a.x; }
    else if (a.y >= a.z) { face = direction.y > 0 ? 2 : 3; st = direction.xz / a.y; }
    else { face = direction.z > 0 ? 4 : 5; st = direction.xy / a.z; }
    float size = distant ? CLOUD_FAR_FACE : CLOUD_FACE;
    float2 at = CLOUD_GUTTER + (atan(st) / QUARTER_PI * 0.5 + 0.5) * (size - 2 * CLOUD_GUTTER) - 0.5;
    int2 corner = int2(face > 2 ? face - 3 : face, face > 2 ? 1 : 0) * int(size) + int2(distant ? CLOUD_FAR_X : 0, 0);
    int2 t = int2(floor(at));
    float2 w = at - t;
    int3 p = int3(corner + t, 0);
    return lerp(lerp(matTexture.Load(p).rgb, matTexture.Load(p + int3(1, 0, 0)).rgb, w.x),
                lerp(matTexture.Load(p + int3(0, 1, 0)).rgb, matTexture.Load(p + int3(1, 1, 0)).rgb, w.x), w.y);
}

// Different parts of the planet sit at different places on the ring of keyframes.
float ringSkew(float3 d) { return 0.55 * (sin(d.x * 2.3 + d.y * 1.7) + sin(d.z * 3.1 - d.x * 1.3 + 1.9)); }

// Centred on the field's mean and scaled back up, so the contrast stays the same half way through.
float ringShape(float3 keyframes, float position) {
    float from = min(floor(position), 2), blend = position - from;
    blend = blend * blend * (3 - 2 * blend);
    float to = from > 1.5 ? 0 : from + 1;
    float3 channels = float3(0, 1, 2);
    float3 weights = float3(channels == from) * (1 - blend) + float3(channels == to) * blend;
    return KEYFRAME_MEAN + (dot(keyframes, weights) - KEYFRAME_MEAN) * rsqrt(dot(weights, weights));
}

// `position` is on the cube [-1, 1]^3 in the planet's frame.
float cloudDensity(float3 position, float2 spin, float ring, float moves, float threshold, bool distant) {
    // The original's pixel grid: 512 cells across a face.
    float3 p = floor(position * 256.00256) / 256;
    float3 direction = normalize(float3(p.x * spin.x + p.z * spin.y, p.y, p.z * spin.x - p.x * spin.y));
    float at = ring + moves * ringSkew(direction);
    at -= 3 * floor(at / 3);
    float density = smoothstep(threshold, threshold + 0.07, ringShape(cloudKeyframes(direction, distant), at));
    return floor(pow(density, 1.3) * 8) / 8;
}

float4 clouds(Input i, float2 footprint) {
    // Colour: light on the cloud (varies), the spin in 1/65536 turns, the place on the keyframe ring.
    uint4 code = colorBytes(i);
    float angle = (code.g << 8 | code.b) / 65536.0 * 2 * PI, ring = code.a / 256.0 * 3;
    float2 spin;
    sincos(angle, spin.y, spin.x);
    float threshold = number(0), moves = number(1);
    float4 tint = float4(number3(2), number(5));

    // Each face fills the middle half of its own cell, four across and two down.
    float2 cell = i.uv * float2(4, 2);
    int face = int(floor(cell.y)) * 4 + int(floor(cell.x));
    float2 uv = saturate((frac(cell) - 0.25) * 2) * 2 - 1;
    float2 pixel = footprint * float2(16, 8);       // Size of a pixel on the [-1, 1] face,
    float cells = max(pixel.x, pixel.y) * 256;      // and in cells of the grid.
    // The original takes one sample. Where a pixel covers several cells that flickers, so there
    // the average of a few is taken.
    int taps = int(clamp(ceil(cells), 1, 4));
    float density = 0;
    [loop] for (int y = 0; y < taps; ++y)
        [loop] for (int x = 0; x < taps; ++x) {
            float2 q = clamp(uv + ((float2(x, y) + 0.5) / taps - 0.5) * pixel, -1, 1);
            float3 p;
            if (face == 0) p = float3(1, -q.y, q.x);
            else if (face == 1) p = float3(-1, -q.y, -q.x);
            else if (face == 2) p = float3(q.x, 1, -q.y);
            else if (face == 3) p = float3(q.x, -1, q.y);
            else if (face == 4) p = float3(-q.x, -q.y, 1);
            else p = float3(q.x, -q.y, -1);
            density += cloudDensity(p, spin, ring, moves, threshold, cells > 4);
        }
    density /= taps * taps;
    if (density < 0.02) return 0;

    // shadeCloud: thin edges sit a bit darker than the dense middle.
    float shade = i.color.r, wrapped = (shade - 0.05) / 0.8;
    return float4(tint.rgb * shade * (0.78 + 0.22 * density), clamp(density * max(wrapped, 0.8), 0, tint.a));
}
