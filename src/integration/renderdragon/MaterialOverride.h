#pragma once

namespace cosmos {
// Lets the graphics card run the Cosmic Horizons shaders for the black hole, clouds, ring sheets,
// tornadoes and auroras.
// Minecraft has no way to add a shader, so while it loads its own compiled materials we hand it
// patched copies, whose translucent mesh shaders also know how to draw those (see
// shaders/space.hlsl). The game's files are never changed. Call before the game loads its materials.
void installMaterialOverride();

// The game has loaded the patched materials, so our shaders can be used.
bool shadersLoaded();

// If the game ever stops while it first uses the patched shaders, the next start goes without
// them. These mark that they have proven themselves: the world is drawing, each kind of shader is
// drawing, or the game is closing normally.
enum class ShaderUse { BlackHole, Clouds, Rings, Storms, Auroras };
void noteWorldFrame();
void noteShaderFrame(ShaderUse use);
void noteShutdown();
}
