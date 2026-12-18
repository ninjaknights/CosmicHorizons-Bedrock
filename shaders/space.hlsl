// The Cosmic Horizons shaders that run on the graphics card: the black hole, the clouds, the
// ring sheets, the tornadoes and the aurora (CC BY-NC-SA 4.0, (c) GHO__ST; each part names the files it comes from).
//
// Minecraft has no way to add a material, so this is built as a replacement for the fragment shader
// of the game's own translucent mesh materials. MaterialOverride.cpp puts it in their place while
// the game loads. Every other draw must come out exactly as before: main() first does what the
// original shader does, and only a texture carrying one of our markers takes another path.
//
// Such a texture also holds the numbers the shader needs (ShaderTexture.h); what changes every
// frame travels in the vertex colours. tools/build_shaders.py compiles this file.

Texture2D<float4> matTexture : register(t0);
SamplerState matSampler : register(s0);

#if PARTICLE
struct Input {
    float4 position : SV_Position;
    float4 color : COLOR0;
    float4 fog : COLOR1;
    float2 uv : TEXCOORD0;
    float3 world : TEXCOORD3;
};
float4 original(Input i, float4 tex) {
    float4 c = tex * i.color;
    c.rgb = lerp(c.rgb, i.fog.rgb, i.fog.a);
    c.rgb = lerp(c.rgb, i.fog.rgb, i.fog.a);
    return c;
}
#else
struct Input {
    float4 position : SV_Position;
    float4 clip : COLOR3;
    float4 color : COLOR0;
    float4 fog : COLOR2;
    float4 light : COLOR1;
    centroid float2 uv : TEXCOORD0;
    float3 world : TEXCOORD3;
};
cbuffer FragmentUniforms : register(b1) {
    float4 OverlayColor, HudOpacity, AlphaMaskedTint, CurrentColor;
};
float4 original(Input i, float4 tex) {
    float4 c = tex;
    c.rgb = lerp(c.rgb, OverlayColor.rgb, OverlayColor.a);
#if LIT
    c *= i.light;
#endif
    float3 masked = lerp(c.rgb, c.rgb * i.color.rgb, c.a) * CurrentColor.rgb * i.color.a;
    c *= i.color * CurrentColor;
    if (AlphaMaskedTint.x != 0) c = float4(masked, 1);
    c.rgb = lerp(c.rgb, i.fog.rgb, i.fog.a);
    c.a *= HudOpacity.x;
    return c;
}
#endif

// ---- Numbers in the texture (ShaderTexture.h) -----------------------------------------------------
// Two texels of marker three quarters along the middle row, then two texels per number.
static int2 dataCorner;
uint3 bytes(int2 at) { return uint3(round(matTexture.Load(int3(at, 0)).rgb * 255)); }
float number(int index) {
    int2 at = dataCorner + int2(2 + index * 2, 0);
    uint3 high = bytes(at);
    uint low = bytes(at + int2(1, 0)).r;
    return asfloat(high.r << 24 | high.g << 16 | high.b << 8 | low);
}
float3 number3(int index) { return float3(number(index), number(index + 1), number(index + 2)); }

// Vertex colours are the same on every corner unless noted, so they arrive as whole bytes.
uint4 colorBytes(Input i) { return uint4(round(i.color * 255)); }
// A scale sent as 13 bits: octaves in 1/256 steps.
float decodeScale(uint high, uint low) { return exp2((high << 8 | low) / 256.0 - 24); }

#include "black_hole.hlsli"
#include "clouds.hlsli"
#include "rings.hlsli"
#include "storm.hlsli"
#include "aurora.hlsli"

float4 main(Input i) : SV_Target {
    float4 tex = matTexture.Sample(matSampler, i.uv);
    // How far the texture coordinates move over a pixel, worked out before any branch.
    float2 footprint = abs(ddx(i.uv)) + abs(ddy(i.uv));
    float3 across = ddx(i.world), down = ddy(i.world);
    uint width, height;
    matTexture.GetDimensions(width, height);
    dataCorner = int2(width * 3 / 4, height / 2);
    uint3 first = bytes(dataCorner);
    [branch] if (all(first == uint3(67, 72, 66)) || all(first == uint3(67, 72, 67)) || all(first == uint3(67, 72, 82)) || all(first == uint3(67, 72, 83)) || all(first == uint3(67, 72, 65))) {
        uint3 second = bytes(dataCorner + int2(1, 0));
        if (first.b == 66 && all(second == uint3(72, 79, 76))) return saturate(blackHole(i)); // CHBHOL
        if (first.b == 67 && all(second == uint3(76, 68, 83))) return saturate(clouds(i, footprint)); // CHCLDS
        if (first.b == 82 && all(second == uint3(73, 78, 71))) return saturate(ringSheet(i, footprint)); // CHRING
        if (first.b == 83 && all(second == uint3(84, 82, 77))) return saturate(stormFunnel(i, across, down)); // CHSTRM
        if (first.b == 65 && all(second == uint3(85, 82, 79))) return saturate(auroraPillar(i)); // CHAURO
    }
    return original(i, tex);
}
