// Port of the Cosmic Horizons ring sheet (CC BY-NC-SA 4.0, (c) GHO__ST):
// core/universe/planet/ring/flat.fsh, include/universe/planet/ring/lod.glsl and
// include/universe/planet/shadow.glsl. The texture (RingTexture.h) holds the ring's strip and its
// mip levels: colours from row 0, alpha from row RING_ALPHA_ROW. Near the camera the sheet thins out
// by as much as the dust (RingDust.cpp) covers, so the two together stay as dense as the strip says.
#define RING_ALPHA_ROW 12
#define RING_TIERS 5
#define RING_TAPS 4

// (x^32 + y^32)^(1/32): a square with slightly rounded corners.
float super32(float2 p) {
    p = abs(p);
    float m = max(max(p.x, p.y), 1e-9);
    p /= m;
    p *= p; p *= p; p *= p; p *= p; p *= p;
    return m * sqrt(sqrt(sqrt(sqrt(sqrt(p.x + p.y)))));
}

float4 ringLevel(float position, int level, int strip) {
    int size = max(strip >> level, 1);
    float at = saturate(position) * size - 0.5;
    int low = int(floor(at));
    float w = at - low;
    int a = clamp(low, 0, size - 1), b = clamp(low + 1, 0, size - 1);
    float3 rgb = lerp(matTexture.Load(int3(a, level, 0)).rgb, matTexture.Load(int3(b, level, 0)).rgb, w);
    return float4(rgb, lerp(matTexture.Load(int3(a, RING_ALPHA_ROW + level, 0)).r, matTexture.Load(int3(b, RING_ALPHA_ROW + level, 0)).r, w));
}

// getRingColor: up to RING_TAPS samples along the strip, weighted by alpha.
float4 ringColor(float position, float footprint, int strip) {
    float texels = footprint * strip;
    int taps = int(clamp(ceil(texels), 1, RING_TAPS));
    float level = min(log2(max(texels / taps, 1)), RING_ALPHA_ROW - 1);
    int fine = int(level);
    int coarse = min(fine + 1, RING_ALPHA_ROW - 1);
    float4 sum = 0;
    [loop] for (int k = 0; k < taps; ++k) {
        float at = position + ((k + 0.5) / taps - 0.5) * footprint;
        float4 s = lerp(ringLevel(at, fine, strip), ringLevel(at, coarse, strip), level - fine);
        sum += float4(s.rgb * s.a, s.a);
    }
    return float4(sum.rgb / max(sum.a, 1e-5), sum.a / taps);
}

float dustCover(float alpha, float strictness) {
    // ringParticleGateExpected: the share of the dust's area at this alpha.
    float need = saturate(-log(1 - min(alpha, 0.999)) * 0.45 / 1.8) * smoothstep(0.03, 0.07, alpha);
    float size = smoothstep(0.08, 0.35, alpha);
    size = size * size * (3 - 2 * size);
    return lerp(need, size * size, strictness);
}

// How much of the sheet is left where dust stands in for it. The distances are in blocks.
float sheetVisibility(float across, float above, float alpha) {
    float reach = number(17);
    if (reach <= 0) return 1;
    float thickness = max(number(16), 1);
    float gap = max(abs(above) - 0.5 * thickness, 0);
    float nearest = sqrt(across * across + gap * gap) + 1e-3;
    if (nearest >= reach) return 1;
    float solid = clamp(alpha, 1e-4, 0.999), tau = 0;
    [loop] for (int t = 0; t < RING_TIERS; ++t) {
        float tier = number(18 + t);
        if (nearest < tier) tau += number(23 + t) * (1 - smoothstep(0.15 * tier, max(tier, 1e-3), nearest));
    }
    float particles = 1 - exp(-tau * dustCover(alpha, number(28)) / 0.45);
    float clear = min(max(0.4 * thickness, 0.065 * reach), reach * 0.5);
    float ramp = lerp(1, smoothstep(log(clear), log(reach), log(nearest)), smoothstep(0.03, 0.07, alpha));
    float target = max(solid * pow(max(ramp, 1e-6), 0.03), particles);
    float left = particles < target ? saturate(log((1 - target) / (1 - particles)) / log(1 - solid)) : 0;
    return (1 - pow(1 - solid, left)) / solid;
}

float4 ringSheet(Input i, float2 footprint) {
    // Colour: sunlight that gets past other bodies (varies), then the scene's scale.
    uint4 code = colorBytes(i);
    float scale = decodeScale(code.g, code.b);
    int strip = int(number(0));
    float inner = number(1), outer = number(2);
    float2 blocks = (i.uv * 2 - 1) * outer;
    float radius = super32(blocks), width = outer - inner;
    // fwidth(ringPos), along whichever axis the radius follows.
    float2 pixel = footprint * 2 * outer;
    float position = (radius - inner) / width;
    float span = (abs(blocks.x) > abs(blocks.y) ? pixel.x : pixel.y) / width + 1e-9;
    if (position < -span || position > 1 + span) return 0;
    float4 color = ringColor(position, span, strip);
    // The original's edges are cut hard; spread over the pixel they cross, they do not shimmer.
    color.a *= saturate(position / span + 0.5) * saturate((1 - position) / span + 0.5);
    if (color.a < 0.035) return 0;

    // From the camera to this point, in the ring's own frame and in blocks.
    float3 toPoint = float3(dot(number3(3), i.world), dot(number3(6), i.world), dot(number3(9), i.world)) / scale;
    float visible = sheetVisibility(length(toPoint.xz), toPoint.y, color.a);
    if (visible < 0.04) return 0;
    color.a *= visible;
    if (color.a < 0.035) return 0;

    // shadeRing
    float3 here = float3(blocks.x, 0, blocks.y);
    float3 toLight = number3(12) - here;
    float lightDistance = max(length(toLight), 1e-6);
    toLight /= lightDistance;
    float glint = max(normalize(toLight - normalize(toPoint)).y, 0);
    float light = 0.07 + 1 + 1.35 * pow(glint, 160);

    // calculatePlanetShadowSoft: the planet stops the light as a ball.
    float edge = number(15) * 2, closest = dot(here, toLight) / edge;
    float miss = length(here / edge - toLight * closest);
    float chord = sqrt(max(0.25 - miss * miss, 0));
    float blocked = -closest + chord >= 0 && -closest - chord <= lightDistance / edge ? 1 : 0;
    float penumbra = max(0.1, max(pixel.x, pixel.y) / edge * 2);
    float shadow = 1 - (1 - smoothstep(0.5 - penumbra, 0.5, miss)) * blocked * 0.8;
    shadow *= lerp(0.2, 1, i.color.r);
    return float4(color.rgb * light * pow(abs(shadow), 1.6), color.a);
}
