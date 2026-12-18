// Port of the Cosmic Horizons tornado surface (CC BY-NC-SA 4.0, (c) GHO__ST):
// core/weather/storm.fsh. The funnel is shaped on the processor (Tornado.cpp, from storm.vsh); the
// left half of the texture is noise.png and each funnel has a row of numbers.
#define STORM_NOISE 256
#define STORM_CELLS 32
static const float TAU = 6.2831853;

float stormNoise(float2 uv) {
    float2 at = frac(uv) * STORM_NOISE - 0.5;
    int2 t = int2(floor(at));
    float2 w = at - t;
    int2 a = t & (STORM_NOISE - 1), b = (t + 1) & (STORM_NOISE - 1);
    return lerp(lerp(matTexture.Load(int3(a, 0)).r, matTexture.Load(int3(b.x, a.y, 0)).r, w.x),
                lerp(matTexture.Load(int3(a.x, b.y, 0)).r, matTexture.Load(int3(b, 0)).r, w.x), w.y);
}

float stormHash(float value) {
    uint b = asuint(value);
    b ^= b >> 16;
    b *= 0x7feb352du;
    b ^= b >> 15;
    b *= 0x846ca68bu;
    b ^= b >> 16;
    return float(b) / 4294967296.0;
}

float stormFlash(float time, float height, float u, float sampled, float seed, float chance, int layer) {
    float slotLength = 6.5 * (0.45 + 0.3 * layer), duration = 2.2 * (1 - 0.2 * layer);
    float shifted = time + seed * 4.7 + layer * 9.13;
    float key = floor(shifted / slotLength) + seed * 17 + layer * 101.0;
    if (stormHash(key + 0.123) > chance * (1 - 0.25 * layer)) return 0;
    float strikeAt = stormHash(key + 5.711) * (1 - duration / slotLength);
    float t = (frac(shifted / slotLength) - strikeAt) * (slotLength / duration);
    if (t < 0 || t > 1) return 0;
    float distanceH = abs(height - stormHash(key + 11.91)) / (0.13 * (0.7 + stormHash(key + 31.3)));
    float seam = frac(u - stormHash(key + 23.47));
    float distanceU = min(seam, 1 - seam) / (0.16 * (0.7 + stormHash(key + 41.9)));
    float shape = (1 - smoothstep(0.45, 1, distanceH)) * (1 - smoothstep(0.45, 1, distanceU));
    if (stormHash(key + 3.77) < 0.22) shape = max(shape, smoothstep(0.35, 0.95, height) * 0.8);
    return shape * lerp(0.55, 1.0, sampled) * smoothstep(0, 0.3, t) * (1 - smoothstep(0.45, 1, t)) * 0.55;
}

float4 stormFunnel(Input i, float3 across, float3 down) {
    // Colour: height, the time in 1/65536 of 900 seconds, the sun on the surface.
    uint4 code = colorBytes(i);
    float height = i.color.r, light = i.color.a;
    float time = (code.g << 8 | code.b) / 65536.0 * 900;
    float cell = i.uv.y * STORM_CELLS;
    int index = int(floor(cell));
    bool shell = (index & 1) == 1;
    float2 uv = float2(i.uv.x * 2 - 0.5, (frac(cell) - 0.25) * 2);
    dataCorner.y += index >> 1;
    float seed = number(0), dustiness = number(1), touch = number(2), strike = number(3), chance = number(4);
    float3 flashColor = number3(5), tint = number3(8), sky = number3(11), ground = number3(14);
    float daylight = number(17), appear = number(18);

    float top = 1 - smoothstep(0.94, 1, height), tip = smoothstep(0, 0.12, height);
    float coarse = stormNoise(float2(uv.x + seed * 0.137, uv.y + time / 50));
    float fine = stormNoise(float2(uv.x * 3 + seed, uv.y * 2 + time / 18));
    float density = lerp(coarse, fine, 0.35);
    if (!shell) {
        float cutoff = smoothstep(0.3, 0.7, density) * 0.85 + stormHash(i.position.x * 0.37 + i.position.y * 1.71) * 0.15;
        if (cutoff > top * appear) return 0;
    }
    float3 normal = normalize(cross(across, down));
    float facing = abs(dot(normal, normalize(i.world)));

    float streaks = 0.82 + 0.18 * sin((uv.x * 9 + height * 6) * TAU);
    float3 color = tint * (density * daylight * streaks * (0.2 + 0.8 * light));
    float3 dust = ground * tint * (daylight * (0.6 + density * 0.8));
    float skirt = (1 - smoothstep(0, 0.12, height)) * touch;
    color = lerp(color, dust, skirt * 0.75 * dustiness);
    color = lerp(color, dust, (1 - tip) * touch);
    color = lerp(color, sky, smoothstep(0.7, 1, height) * 0.75);
    float flash = strike * 0.55 * coarse;
    if (chance > 0)
        for (int layer = 0; layer < 3; ++layer) flash = max(flash, stormFlash(time, height, uv.x, coarse, seed, chance, layer));
    color = lerp(color, flashColor, saturate(flash));
    float alpha = tip;
    if (shell) alpha = lerp(density * 0.8 * lerp(0.55, 1.0, smoothstep(0, 0.6, facing)), 0.8, skirt * 0.5 * dustiness) * top * tip * appear;
    return float4(color, alpha);
}
