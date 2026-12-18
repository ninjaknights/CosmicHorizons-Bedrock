// Port of the Cosmic Horizons aurora (CC BY-NC-SA 4.0, (c) GHO__ST): core/weather/aurora.fsh. The
// pillars are placed on the processor (Aurora.cpp, from aurora.vsh); the left part of the texture
// holds twelve numbers for each, sixteen pillars a row.
#define AURORA_COLUMNS 16
#define AURORA_ROWS 128

float4 auroraPillar(Input i) {
    float3 top = number3(0), upper = number3(3), mid = number3(6), bottom = number3(9);
    float gradient = number(12), blend = number(13), sizeX = number(14), thickness = number(15), fadeEnd = number(16);
    float2 phase = float2(number(17), number(18));
    float3 camera = number3(19);

    dataCorner = int2(int(floor(i.uv.x * 4 / 3 * AURORA_COLUMNS)) * 24 - 2, int(floor(i.uv.y * AURORA_ROWS)));
    float3 middle = number3(0);
    float2 along = float2(number(3), number(4));
    float tip = number(5), brightness = number(6), halfLength = number(7), tall = number(8), extra = number(9), start = number(10), slope = number(11);

    // Into the pillar's box: along the curtain, up, across it.
    float3 ray = normalize(i.world - camera);
    ray = float3(dot(ray.xz, along), ray.y, dot(ray.xz, float2(-along.y, along.x)));
    float3 from = -float3(dot(middle.xz, along), middle.y, dot(middle.xz, float2(-along.y, along.x)));
    float halfDepth = thickness * 0.5;
    float3 extent = float3(halfLength, tall * 0.5, halfDepth);
    float3 low = (-extent - from) / ray, high = (extent - from) / ray;
    float3 nearer = min(low, high), farther = max(low, high);
    float enter = max(max(max(nearer.x, nearer.y), nearer.z), 0), leave = min(min(farther.x, farther.y), farther.z);
    if (leave <= enter) return 0;

    float at = (enter + leave) * 0.5;
    float farFade = 1 - smoothstep(fadeEnd * 0.35, fadeEnd, at);
    float fade = farFade * farFade * smoothstep(sizeX * 0.15, sizeX * 0.45, at);
    float3 hit = from + ray * at;
    float fromTop = saturate(0.5 - hit.y / tall);
    float2 section = float2(hit.x / halfLength, hit.z / halfDepth);
    float soft = saturate(1 - dot(section, section));
    float2 power = section * section;
    power *= power;
    power *= power;
    float edge = max(saturate(1 - power.x - power.y), soft * 0.18);
    float place = start + hit.x * slope;
    float streak = saturate(0.5 + 0.28 * sin(place * 0.105 + phase.x) + 0.2 * sin(place * 0.19 - phase.y) + 0.12 * sin(place * 0.43 + phase.x * 2));
    float rayTip = clamp(tip + 0.22 * (streak - 0.5), 0.35, 1);
    float below = max(rayTip - fromTop, 0);
    float hem = 1 + 1.5 * exp(-below * 14);
    float tipFade = 1 - saturate((fromTop - rayTip) * 12);
    float wobble = 0.88 + 0.12 * sin(fromTop * 10 + phase.x * 3);
    float heightFade = lerp(fromTop * fromTop * fromTop, 1, gradient);
    float density = heightFade * tipFade * edge * hem * wobble * (0.35 + 0.65 * streak * streak) * (leave - enter) * 0.03;
    float alpha = density / (1 + density);
    if (alpha < 0.002) return 0;

    float t = saturate(fromTop + extra);
    float3 color = t < 0.4 ? lerp(top, upper, t / 0.4) : t < 0.7 ? lerp(upper, mid, (t - 0.4) / 0.3) : lerp(mid, bottom, (t - 0.7) / 0.3);
    return float4(color * (1.2 / 1.3 * alpha * fade * blend * brightness), 1);
}
