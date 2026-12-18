# Cosmic Horizons technique study

Source studied: [Manyaarvadiya/CosmicHorizons](https://github.com/Manyaarvadiya/CosmicHorizons) (Java, Fabric). The repository is licensed **CC BY-NC-SA 4.0**, copyright "GHO__ST". GHO__ST has since given permission to port the mod to Bedrock as Cosmic Horizons Bedrock. This document records the techniques and reference values studied before that. The textures and the ported shader code are listed, with their CC BY-NC-SA attribution, in `assets/cosmic-horizons/NOTICE.md`.

The biggest constraint on reuse: Cosmic Horizons draws planets with its own GLSL shaders, one fragment per pixel. Cosmic Horizons Bedrock can only submit triangles to vanilla RenderDragon materials (`particles_opaque`, `particles_add`, `particles_blend`) with per-vertex color and one texture. So each per-pixel effect below is mapped to a **per-vertex** or **baked-texture** equivalent.

## 1. Surface lighting (`SurfaceLayer`, `surface.fsh`, `wrap_diffuse.glsl`)

**What they do**
- **Wrapped diffuse:** `max((N·L + w) / (1 + w), 0)` with `w ≈ 0.1455`. The terminator sits slightly past 90°, so the lit area wraps a bit around the edge instead of cutting off hard. They reuse the same `w` for the surface, the detail levels, clouds and the atmosphere's sun mask so the terminator never shifts between layers.
- **Ambient:** 0.04 when seen in space, and 0 when the planet is drawn in another body's sky.
- **Specular:** Phong reflection, strength 1.2 and shininess 128, gated by a per-texel specular map. This gives glints on oceans only.
- **Night map:** blended in on the dark side with weight `clamp(-N·L) × nightAlpha`, giving city lights. A separate emissive map is added on top.
- **Gas giants:** a flow map animates the albedo UVs (speed 1.0, intensity 0.28).
- **Lighting space:** the light direction is computed in the planet's local space, using the inverse model matrix.

**Cosmic Horizons Bedrock adaptation**
| Technique | How | Effort |
| --- | --- | --- |
| Wrapped diffuse, shared `w` | Replace `max(0, N·L)` in `lighting()` with the wrap formula. Use the same `w` in `appendAtmosphere`. | Trivial |
| Ambient 0.04 | We use 0.05. Keep it close. | — |
| Night lights | Add a night-light cell per planet to the atlas. Draw an additive (`particles_add`) copy of the dark faces with vertex color = `clamp(-N·L)`. | Small |
| Ocean glints | Add a specular-mask cell. Each frame, compute a per-vertex Phong term on the 8×8 grid and draw additively. Shininess has to drop to about 16–32 because we only have vertices, not pixels. | Medium |
| Gas flow | Scroll the band texture's U per frame. This needs a wrapping band strip instead of per-face cells. | Medium |

## 2. Cube atmosphere (`AtmosphereLayer`, `atmosphere.fsh`, `intersect.glsl`)

This is the effect that most defines their look.

**What they do**
- **Shell:** the atmosphere is a cube **1.2× the planet's size** (`ATMOSPHERE_RATIO`). We use 1.04–1.07. They draw it as an inverted cube (back faces only), so it still works when the camera is inside, and they turn off depth testing for it.
- **Ray march:** for each pixel, a ray from the camera is intersected with the outer and inner boxes (slab test), then sampled in about 6 steps between the two hits. Distant atmospheres get fewer steps (3 or 2).
- **Density:** `exp(-h × falloff) × (1 - h)`, where `h` is the normalized height above the inner box. Height uses a box-shaped distance, `length(max(|p| - r, 0)) + min(max(|p|), r)`, so the glow follows the cube's flat faces and edges, not a sphere.
- **Color:** Rayleigh-style per channel, scaled by `(400 / λ)^4 × scatter`. Defaults are λ = (700, 530, 440) nm, scatter 20, falloff 3.5. Light along the ray is reduced as density accumulates.
- **Sun mask:** a smoothstep from the wrapped terminator to N·L = 0.15, so the night side has no glow.
- **Output:** the color is normalized by its brightest channel, with alpha `1 - exp(-max)` and ordinary alpha blending.

**Cosmic Horizons Bedrock adaptation (recommended next step)**
Do the ray march on the CPU, once per vertex, each frame:
1. Subdivide each atmosphere shell face into a 12×12 grid. That's 6 × 144 vertices per planet, about 2.6k for three planets.
2. For each vertex, cast a ray from the camera (in planet-local space, using the transposed rotation) through the vertex. Intersect it with the outer and inner boxes and take 5 density samples using the box distance above.
3. Write the resulting color and alpha into the vertex, and draw the shell with `particles_blend`, or `particles_add` for a softer look.
4. Grow the shell to about 1.15–1.2× and make the thickness configurable.

That's about 2.6k vertices × 5 samples per frame, which is negligible CPU work. The glow then thickens toward the cube's silhouette and edges, and changes with viewing angle. That's the Cosmic Horizons look, and the current fixed "bright border" texture can't produce it. Vertex interpolation softens the limb compared with their per-pixel version, so raise the grid density on the nearest planet.

## 3. Detail levels and culling (`LodSelector`, `DetailTier`, `CullBounds`)

**What they do**
- **Coverage:** each body's coverage is `scale × projectionScale / distance`. Thresholds of 0.25, 0.08, 0.02 and 0.005 split it into five tiers: FULL, HIGH, MEDIUM, LOW and MINIMAL.
- **What lower tiers drop:** specular, flow and normal maps first, then the material entirely, and they use fewer atmosphere steps.
- **Culling bounds:** a sphere of `edge × 0.866` (half the cube's diagonal), times 1.2 for planets with atmospheres and times 2 for stars and black holes to include their glow. Ring bounds use the outer scale.
- **Warm-up:** each pipeline is rendered once at scale 0 so its shaders and buffers are built before the body comes into view.

**Cosmic Horizons Bedrock adaptation**
- **Detail tiers:** compute coverage from our compressed scene. Use it to pick the grid size (16 / 8 / 4 / 2 / 1 subdivisions), the atmosphere grid, and whether to draw the glint and night passes.
- **Culling:** test the bounds against the frustum. This needs the view-projection matrix from `ScreenContext.camera`, which still has to be verified.
- **Warm-up:** our equivalent is uploading the texture atlas early. Already done (the atlas is generated in the background).

## 4. Cube-planet geometry helpers (`PlanetFrame`)

**What they do**
- **Distance:** "reach" (how far a point is from the planet) is measured as the largest local-space axis, not the straight-line distance, so every point on a face counts as equally far out.
- **Current face:** whichever local axis is largest, with **hysteresis**. The previous face is kept until another axis is more than about 10% larger (`KEEP = 0.9`), so it doesn't flicker near edges.
- **Local frame:** a tangent / face-normal / bitangent frame aligns the player to the face they are over.

**Cosmic Horizons Bedrock adaptation**
Use this when we get to approaching planets: atmosphere entry, aligning camera "up" to a face, and measuring distance to the surface for scale transitions. The near-plane problem (see the README) can also use reach to decide when to switch the near planet out of the shared scene compression.

## 5. Rings (`Ring`, `RingLayer`, `RingParticle*`)

**What they do**
- **Ring object:** each ring has its own rotation, an inner/outer scale (default 1 to 2), and a horizontal 1-D gradient texture.
- **Particle field:** rocks appear within `particleLod` (512 blocks): 2000 particles, size 180, volume height 30. Each particle picks a random face from a six-sided atlas. The field has its own detail levels.

**Cosmic Horizons Bedrock adaptation**
- **Texture:** we already sample a 1-D band texture. Make the ring a list of objects with their own tilt instead of always using the planet's equator.
- **Rocks:** small textured cubes, drawn as instanced CPU geometry, only within a distance threshold. Cube rocks suit the art direction.

## 6. Background and stars (`SkyboxBaker`, `stars.glsl`, `field.glsl`)

**What they do**
- **Galaxy:** a procedural galaxy is baked **once** into a cubemap framebuffer, keyed on a seed. The galaxy is a disc whose density field has y squashed 10×, a central void, and a core/middle/edge color gradient. There's an optional quasar variant.
- **Stars:** thresholded noise, `clamp(pow(n, p) × 4 - 2, 0, 1) × 0.5`. Only the noise peaks survive as stars.
- **Shooting stars:** separate events.

**Cosmic Horizons Bedrock adaptation**
- **Galaxy band:** we already bake stars into the texture. Add a dedicated, non-repeating set of six backdrop cells (or a separate 6 × 256² texture) carrying a seeded Milky-Way-style band, using the same "flattened disc density × color gradient" idea. Overlay the tiled star cells on it.
- **Stars:** thresholded noise is an alternative to our random texels, giving natural clustering.

## 7. Data model (`Planet`, `Atmosphere`, `Ring`, `Orbit`, `SkyBody`, `Defaults`)

Useful as a template for Cosmic Horizons Bedrock's JSON config (milestone 3):

- **Planet:** `type` (NORMAL | GAS) and texture slots (albedo, night, emissive, specular, normal, flow, plus emission settings). It also has an optional atmosphere, optional clouds and a list of rings.
- **Atmosphere:** `falloff` (3.5), `scatter` (20), and `wavelength` as RGB in nanometers (700/530/440; they suggest a usable range of about ±100 nm, overall 300–800). Specifying color as wavelengths makes physically plausible tints easy. A red planet uses longer wavelengths, for example.
- **Ring:** rotation, scale (inner, outer), texture, and particle count / size / height / visibility distance.
- **Orbit:** rotation, angular speed vector (1 = one day cycle), distance. That's simpler than Keplerian orbits, and Keplerian is what our spec asks for.
- **SkyBody:** a body as seen from another body's sky, with scale, rotation, orbit and moon phases.
- **Star:** temperature (5800 K), luminosity (1.4), and sun, inner and bloom colors.

## 8. Vanilla sky handling (`VanillaSky`, `SkyFade`, `SkyAltitude`)

They capture the vanilla sky call and replay it with additive blending and a longer far plane while inside an atmosphere. They fade between space and planet sky by altitude. This is relevant to us only once there is planetary terrain or a planet-surface sky, which is out of scope for now.

## Recommended order

1. Wrapped diffuse with a shared `w` (minutes).
2. CPU ray-marched cube atmosphere per vertex, with a 1.2× shell and wavelength colors (biggest visual gain).
3. Night-light and ocean-glint additive passes.
4. Detail tiers and frustum culling from coverage.
5. Baked galaxy band in the backdrop.
6. Ring rock cubes, and gas-band flow.
7. JSON schema modeled on section 7, with wavelength atmospheres.
8. Face hysteresis and local frames (`PlanetFrame`-style) for planet approach.
