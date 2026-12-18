# Cosmic Horizons Bedrock

Cosmic Horizons Bedrock is a port of [Cosmic Horizons](https://github.com/Manyaarvadiya/CosmicHorizons) by GHO__ST to Minecraft Bedrock, made with GHO__ST's permission. It reads the Cosmic Horizons universe data and adds one void dimension per star system to every local world. The dimensions are registered through [MoreDimensions](https://github.com/LiteLDev/MoreDimensions). Inside each one, the native client renderer draws that system as textured 3D cube bodies, as Cosmic Horizons does on Java Edition:

| Dimension | System | Bodies |
| --- | --- | --- |
| `cosmos:solar_system` | Solar System | the Sun, Mercury, Venus, Earth and the Moon, Mars, Jupiter and Europa, Saturn and Titan, Uranus, Neptune, Pluto |
| `cosmos:alpha_centauri` | Alpha Centauri | the stars Rigil Kentaurus, Toliman and Proxima, and the planet Boreas |
| `cosmos:b1400_centauri` | B1400 Centauri | the star J1407; J1407b, a giant with eight rings; Sin |
| `cosmos:gaia_bh_1` | Gaia BH 1 | the black hole Gaia with its accretion disc, the star Vega, and Erebus, which has a ring and city lights |

Every system is drawn with:

- **Planets:** the Cosmic Horizons textures, with night-side city lights where a body has them. Rings use their texture strips, and ring planets cast shadows on their rings. Near a ring, its sheet thins out into tumbling dust cubes in the ring's own colours; inner dust orbits faster. A surface is generated for any body whose texture file is missing.
- **Close-ups:** the one or two planets nearest you switch to their full-resolution textures (512 texels per face), lit per texel the way Cosmic Horizons' surface shader lights them. Boreas, Sin and Erebus show their normal and specular maps, with craters and a highlight that follows your view. The bands on Jupiter, Saturn, Uranus, Neptune and J1407b flow. Venus's lava glows on its night side.
- **Atmospheres:** a cube shell about 20% larger than the planet. Its haze is ray-marched every frame, so it thickens toward the silhouette and fades on the night side.
- **Clouds:** on Earth and Venus, the Cosmic Horizons cloud shader on a shell above the surface. The clouds drift and slowly change shape.
- **Stars:** granulated cube stars coloured by their temperature, inside the Cosmic Horizons star glow, plus a lens flare when you look toward a star.
- **Black hole:** drawn by the Cosmic Horizons black hole shader on the graphics card, every pixel of every frame. The sky and the far side of the accretion disc bend around the event horizon, with a photon ring and a soft glow.
- **Sky:** each system's skybox: a tilted galaxy band with dust lanes and two star layers, using that system's colours and seed. It is baked at startup and replaces the vanilla sky.
- **Lighting:** planets are lit by their nearest star. Bodies shadow each other, so moons eclipse their planets and planets eclipse their moons.

**Target:** Minecraft for Windows 1.26.60.5 with LeviLamina 26.60.13 or a later 26.60 release, and MoreDimensions 0.16.0. The universe, meshes and texture atlas are independent of Minecraft (`src/universe`, `src/rendering`). Version-specific code lives in `src/integration`. See the [technical investigation](docs/rendering-research.md) for sources and open runtime questions.

## Install

With Minecraft closed, extract `CosmicHorizonsBedrock-0.12.2-client-win64.zip` into the `mods` directory of your modded instance (LeviLauncher or BedrockNexus), replacing the old `CosmicHorizonsBedrock` folder. The zip contains both `CosmicHorizonsBedrock/` and LeviMC's unmodified `more-dimensions/` client build (LGPL-3.0, license included).

The mod folder carries its own behavior and resource packs (the Cosmic Horizons blocks). LeviLamina adds them to every world, so there is nothing to activate.

**Upgrading from 0.4.0:** before updating, return every player to the overworld. Version 0.5.0 replaces `cosmos:space` with one dimension per system, and the solar system now lives in `cosmos:solar_system`. A player saved inside `cosmos:space` would be in a dimension that no longer exists.

**Upgrading from AstralEngine 0.3.0:** return every player to the overworld, then delete `mods/AstralEngine`. Version 0.4.0 renamed the mod, so the old folder would load a second copy. The old `astral:space` dimension no longer exists.

## Travel

In any local world with cheats enabled, switch to Creative or Spectator so you don't fall into the void, then run `/planet <body>` from any dimension. For example:

```
/planet earth
/planet saturn
/planet j1407b
/planet gaia
```

`/planet` (operator only) moves you into the body's system and places you beside it, facing it:

- **Planets and moons:** three edges out, on the lit side.
- **Stars:** four edges out.
- **Black hole:** one edge out, above the disc.

Every body in the tables below can be named. If two systems ever share a body name, the command lists it as `<system>_<id>`. To enter a system without `/planet`, run `/execute in cosmos:solar_system run tp @s 0 8000 60000`, or use LeviLamina's `/tpdim`. To return, run `/execute in overworld run tp @s ~ ~ ~`.

**F8** hides or shows the scene. Fly toward a body to see its edges, terminator and atmosphere. To cover distances faster, multiply flying speed with `/spacespeed <multiplier>` (operator only, up to 1000). For example, `/spacespeed 50` flies at about 550 blocks/s, or double that while sprinting. Walking speed is capped at 10×, and `/spacespeed reset` restores normal speed. The setting stays on the player until it is reset. Above about 1000×, one tick's movement lands beyond the loaded chunks and the game holds the player in place. For long trips, use `/planet`.

Positions and sizes come from the Cosmic Horizons data, lifted by 8000 blocks so every system sits above the void-damage zone. The centers below are where each body starts on the world's first tick.

### Solar System (`cosmos:solar_system`)

| Body | `/planet` name | Edge (blocks) | Center at tick 0 (X, Y, Z) | Features |
| --- | --- | ---: | --- | --- |
| Sun | `sun` | 8,000 | 0, 8000, 0 | 5,800 K star |
| Mercury | `mercury` | 350 | -20550, 8000, 30500 | |
| Venus | `venus` | 870 | -21600, 8000, 48250 | atmosphere, clouds |
| Earth | `earth` | 915 | -13750, 8000, 73500 | atmosphere, clouds, city lights |
| Moon | `moon` | 300 | -14950, 8500, 68400 | |
| Mars | `mars` | 490 | 17000, 8000, 110000 | atmosphere |
| Jupiter | `jupiter` | 4,800 | -156750, 8000, 33600 | atmosphere |
| Europa | `europa` | 270 | -141800, 9300, 42200 | atmosphere |
| Saturn | `saturn` | 4,000 | 60850, 8000, 195200 | atmosphere, ring |
| Titan | `titan` | 220 | 53550, 9100, 198850 | atmosphere |
| Uranus | `uranus` | 3,300 | 254650, 8000, 117200 | atmosphere, ring |
| Neptune | `neptune` | 3,100 | 429400, 8000, 92250 | atmosphere, ring |
| Pluto | `pluto` | 200 | 548250, 8000, 179500 | |

### Alpha Centauri (`cosmos:alpha_centauri`)

| Body | `/planet` name | Edge (blocks) | Center at tick 0 (X, Y, Z) | Features |
| --- | --- | ---: | --- | --- |
| Proxima | `proxima` | 4,000 | 0, 8000, 0 | 1,000 K star |
| Rigil Kentaurus | `rigil_kentaurus` | 11,500 | -4200, 8000, 281000 | 6,600 K star |
| Toliman | `toliman` | 9,500 | 24500, 8000, 288500 | 5,000 K star |
| Boreas | `boreas` | 950 | 35000, 8000, 0 | atmosphere |

### B1400 Centauri (`cosmos:b1400_centauri`)

| Body | `/planet` name | Edge (blocks) | Center at tick 0 (X, Y, Z) | Features |
| --- | --- | ---: | --- | --- |
| J1407 | `j1407` | 15,500 | 0, 8000, 0 | 4,400 K star |
| J1407b | `j1407b` | 5,500 | 350000, 8000, 0 | atmosphere, 8 rings |
| Sin | `sin` | 500 | 290000, 8600, -111000 | atmosphere, orbits J1407b |

### Gaia BH 1 (`cosmos:gaia_bh_1`)

| Body | `/planet` name | Edge (blocks) | Center at tick 0 (X, Y, Z) | Features |
| --- | --- | ---: | --- | --- |
| Gaia | `gaia` | 24,000 | 80000, 10000, 4500 | black hole, accretion disc |
| Vega | `vega` | 10,000 | 0, 8000, 0 | 30,000 K star |
| Erebus | `erebus` | 1,515 | 20000, 8000, 0 | atmosphere, ring, city lights |

## Landing

The Moon (`cosmos:moon`) and Mars (`cosmos:mars`) have their own dimensions, generated from the Cosmic Horizons terrain data: craters, maria, highlands and basalt spikes on the Moon, and the Martian plains, dunes and ice on Mars, with their ores. Every Cosmic Horizons block that terrain uses is in the mod's packs, with its texture, hardness, tool and drops.

- **Going down:** fly into a body's box (its cube plus 20%). You arrive over the middle of its world, 48 blocks above the ground (the overworld: at y 330). Cosmic Horizons drops you from y 925, but Bedrock's fog is a sphere around the camera, so ground that far below can't be seen. Flying into Earth takes you to the overworld.
- **Going back up:** climb above y 1000 on the Moon, Mars or the overworld. You return to space just outside the body, on the side facing the Sun, looking at it.

Other bodies with a Cosmic Horizons dimension (Jupiter and the rest) have no terrain data yet, so you fly through them.

### On the planets

- **Sky:** each planet draws its own Cosmic Horizons sky. The Moon is black with the galaxy skybox, Earth going through its phases (one cycle every 32 days), the Sun and Mars, and black fog. Mars has an orange sky and fog, blue sunsets, a skybox that fades out by day, and the Sun, Earth and Saturn. The bodies keep their Cosmic Horizons sizes and paths across the sky as the day goes by.
- **Gravity:** 0.17 on the Moon and 0.38 on Mars, for players and mobs alike. Falls hurt in proportion. Space itself has no gravity. Survival players still get Slow Falling for the drop on arrival, removed on landing.
- **Air:** in space and on every Cosmic Horizons body, a Survival player without all four space suit pieces loses a heart a second (Cosmic Horizons' Anoxia). Inside a star they lose two (Scorched). As in Cosmic Horizons, the suit has no recipe: take it from the creative inventory. In space, the full suit lets you fly (double-tap jump), standing in for Cosmic Horizons' suit thrusters.
- **Dust:** lunar dust, martian dust, scorched dust and volcanic sand fall like sand.
- **Meteors:** showers and crashes roll every 2 minutes on the Moon and 2 minutes 20 seconds on Mars (and, rarely, on Earth), with Cosmic Horizons' odds. Meteors come in three sizes and three materials (carbon, iron and stone) and streak in as Cosmic Horizons' own rock models, glowing at the front and trailing flames that grow as they come down through air (on the airless Moon they stay dark). Where one lands it digs a dent along its path, flings some of the dug blocks, throws smoking, spinning magma shards and, nine times in ten, buries a weathered meteorite of its material and size (Cosmic Horizons' nine meteorite structures: graphite and carbon, raw iron and iron ore, or iron-rich deepslate and nickel, in deepslate). Obsidian and bedrock take no dent. Where there is air, landings and shards can start fires. `/meteors shower`, `/meteors crash` and `/meteors clear` start or stop them where you stand.
- **Flag:** place it on any side of a solid block that has room for its two blocks; it stands in the sixteenth of the face you click, with its cloth turned towards you and waving in the wind (full on Earth, half in the Nether and the End, a quarter on Mars, barely stirring where there is no air). Use a banner on it to colour the cloth, and sneak with an empty hand to take the banner back. There is no recipe, as in Cosmic Horizons: find it in the creative inventory or use `/give @s cosmos:flag`.
- **Marshmallows:** use a roasting stick to put a marshmallow on it. Hold it and look at a lit campfire (no need to hold use) to roast it through toasted, gooey, golden, perfect, charred and flaming; past charred it keeps burning and is lost at the end. Eating gives Cosmic Horizons' effects (Saturation, Regeneration; Hunger and Poison when burnt; fire when flaming) and returns the stick.
- **Storms:** on Mars (and rarely on Earth), a twister, tornado or thunder storm can roll every 2.5 minutes, with Cosmic Horizons' odds, sizes and lifetimes. Funnels are Cosmic Horizons' own tornado and twister models, drawn with its storm shader: twisted by scrolling noise, flashing from inside, with blocks flying around them under a darkened sky. They come down over a minute, wander toward the nearest player, swirl and fling whatever is around them, hurt at the core, rip soft blocks off the ground and lift away again. Thunder storms bring several funnels and lightning. `/storm twister`, `/storm tornado`, `/storm thunder` and `/storm clear` start or stop them near you.
- **Aurora:** every third night (the first night of a world, then every third day), curtains of green light hang over Earth's cold and taiga biomes and Mars' polar flats. They are drawn with Cosmic Horizons' own aurora shader: tall rays of light standing side by side in drifting, waving curtains, in the planet's colours, fading in as the sky darkens. `/aurora show` shows it every night in any biome of Earth or Mars; `/aurora auto` goes back to Cosmic Horizons' rules.
- **Throwables:** steel balls bounce and drop back as items once they stop. Blast charges stick where they land and explode after 3 seconds (a bit stronger than TNT), setting off other charges caught in the blast. Black hole grenades rest, rise, bob, collapse, then open a black hole for 11 seconds that pulls creatures within 10 blocks and swallows blocks within about 6.

### Ships

The Steel Ship is in the creative inventory under Equipment. Use it on the ground to place it, then use the ship to board it. Hit it to break it back into the item.

The ship, its animations, thrusters, camera and flight are ported from Cosmic Horizons. It flies in two ways:

- **In space:** the ship turns and rolls freely. The mouse works like a stick that returns to the middle: up and down pitch, left and right roll. W and S also pitch, and A and D turn the nose left and right. Hold Space for thrust; the ship drifts when you let go.
- **On a planet, or close above one:** the landing gear is out and the ship hovers upright. Hold Space to rise. W and S tilt it forward and back and A and D to the sides, which moves it that way. The mouse turns it. Let go of Space and it sinks until it stands.
- **Brake (space only):** hold X to fire the reverse thrusters.
- **Boost (space only):** hold Ctrl with Space.
- **Turn around (space only):** Ctrl and X together flip the ship to face the other way and fire the main engines, to slow down or head back.
- **Look around:** V switches the mouse between steering and looking around the ship.
- **Views:** F5 switches between the cockpit and the cameras outside.
- **Leave:** sneak.
- **Travel:** fly into a planet's box in space to land there with your ship. Climb above the planet's horizon (y 1000) to return to space with it.

### Known differences on planets

- **Mobs:** nothing spawns naturally on the Moon, on Mars or in space. This matches Cosmic Horizons, which has no mobs: its biomes there list no spawners.
- **Weather:** ripped blocks break where they are instead of some being flung, and storms have no dust at their foot. Storms don't survive a reload. Auroras have no bloom; on Earth "cold" means a biome at least as cold as a taiga. Without the shaders (see below), funnels are plainer and auroras are ribbons of light. The glow on falling meteors is worked out per face rather than per pixel.
- **Black hole grenade:** shown as portal particles, without Cosmic Horizons' lensing sphere.
- **Suit:** Bedrock flight instead of Cosmic Horizons' thruster physics and body roll.
- **Ships:** no boom rings, exhaust splash on the ground or reentry glow. Only the host's keyboard flies a ship; other players on a LAN world can ride but not steer. Taking a ship between space and a planet replaces it with a new one under you, so its name and damage don't carry over. Each flight is recorded in `data/flight.csv` in the mod's folder, to find out what went wrong when something does. If the mod can't take over the camera, for example after a game update, the ship flies with Minecraft's own camera and `logs/latest.log` says so.
- **Flag:** a block holds one pole instead of up to 16. Banners give the cloth their base colour; patterned banners can't go on, and stay in your hand. The cloth doesn't react to players brushing past, and bounces once when its chunk loads as well as when it is placed.
- **Blocks:** quartz fragments, jagged slagslate and dust layers are placed in their default shape.
- **Drops:** Fortune and experience from ores aren't supported by Bedrock block packs.

## Motion

Planets, moons and stars stand still, as in Cosmic Horizons, so ships can hover over them, leave and land. Clouds, gas bands, ring dust and the black hole's disc move with the world's tick count and pause with the game.

Each body is shrunk toward the camera by its own factor. This keeps its exact direction, shape and apparent size, and gives every body its own depth slot in true distance order, so nearer bodies still cover farther ones. Everything ends up within 34 blocks of the camera, and a star grows to its true size as you approach it. The sky backdrop sits 48 blocks out, so it also hides anything built farther away than that in a system dimension. Use a render distance of at least 6 chunks so fog and the far plane don't clip the backdrop. The bodies have no collision.

**Graphics mode:** turn Vibrant Visuals off (use Fancy or Simple). It isn't supported yet: it makes space look very dark, and the black hole may not show.

### Known differences from Cosmic Horizons

- **Clouds:** without the shader (see below), a single still layer that turns with the planet.
- **Close-ups:** lighting is worked out on the CPU and refreshed 4 to 10 times a second rather than every frame. Bands and highlights refresh only on the faces in view. Distant planets use a half-resolution atlas without normal maps, specular highlights or flowing bands, like Cosmic Horizons' lower detail tiers. Surface emission is not drawn, because it only feeds Cosmic Horizons' bloom pass.
- **Black hole:** lensing bends the sky and stars, but planets behind the hole are not bent.
- **Ring dust:** placed by the processor, and always opaque.
- **Shaders:** Minecraft cannot add shaders, so the mod hands the game patched copies of two of its own compiled materials while it starts (in `mods/CosmicHorizonsBedrock/data/shaders`; the game's files are not changed). If the shaders can't be used, for example after a game update, the processor draws the black hole instead, 10 to 30 times a second, and clouds and ring sheets are simpler. If the game ever stops while first using the shaders, the next start leaves them off until you delete `data/shaders/trial`. `logs/latest.log` says what is in use.
- **Lens flare:** bodies can hide it, but blocks can't.
- **Main menu:** Minecraft's own. Cosmic Horizons replaces it with a live space scene.

## Build

Install Visual Studio C++ Build Tools with the Windows SDK, and put LLVM 22 and XMake 3.1.3 on PATH. Then run these from the project root:

```powershell
xmake f -p windows -a x64 -m release --target_type=client -y
xmake build -y CosmicHorizonsBedrock
xmake build -y space-test
xmake run space-test
```

XMake downloads LeviMC's pinned LeviLamina and MoreDimensions client releases, verifies their SHA-256 hashes, and generates Windows import libraries with LLVM. It takes headers from the matching source revisions. The first build needs internet access. The build copies `assets/cosmos` to `bin/CosmicHorizonsBedrock/cosmos`, and the packs to `behavior_packs` and `resource_packs` beside it.

`worldgen-test` generates the Moon and Mars from `assets/cosmos/worldgen` and checks that the data loads, that generation is deterministic and the same on every thread, its speed, relief and chunk borders. It writes top-down, biome and cut-away pictures (`moon-top.png` and so on). Pass the Cosmic Horizons block texture folder to colour them.

The block and item packs in `assets/packs` are generated from a Cosmic Horizons checkout, after changing the generator or updating Cosmic Horizons:

```powershell
python tools/build_packs.py <CosmicHorizons checkout> <version>
```

It reads the block properties from `CosmosBlocks.java`, and the models, block states, textures, tool tags, loot tables and English names from the resources.

`space-test` loads the universe from `assets/cosmos`, then builds every system's texture atlas. It checks:

- cube edges match their neighbouring faces, on the bodies and on the skies
- ring profiles, cloud cover, the accretion disc and star colours
- triangle winding, and that every vertex stays inside the backdrop
- depth slots, from many camera positions
- lighting, ring shadows and eclipses
- the lens flare in front of and behind the camera
- the ray-traced black hole from five viewpoints
- close-up surfaces: seams, the night side, normal maps, a specular highlight, flowing bands and partial refreshes

Pass a prefix to write each atlas, the black hole views and the close-up surfaces as `.pam` images.

`ship-test` flies the ship without the game: thrust, landing, walls, entering and leaving planets, the camera and the pilot's seat. `aurora-test` compares the aurora with Cosmic Horizons' shader worked out pixel by pixel. Both write pictures.

The black hole, cloud, ring, storm and aurora shaders are in `shaders/`, compiled together as `space.hlsl`. After changing them, or when a game update changes the game's materials, rebuild and test it against the game's own files:

```powershell
pip install lazurite
python tools/build_shaders.py "<game folder>\data\renderer\materials"
xmake build -y shader-test
xmake run shader-test "<game folder>\data\renderer\materials"
```

`shader-test` draws on the graphics card and on Microsoft's software renderer, with every shader model the game ships. It checks that ordinary meshes come out exactly as with the game's shaders, that the black hole matches the processor's version from nine viewpoints, and that clouds, ring sheets, storms and auroras match theirs. Pass a prefix as well to write pictures of whole scenes.

## License

Cosmic Horizons Bedrock is a port of [Cosmic Horizons](https://github.com/Manyaarvadiya/CosmicHorizons) by GHO__ST, made with their permission. As GHO__ST asked, the whole project, code and assets alike, is licensed under the same license as Cosmic Horizons: [Creative Commons Attribution-NonCommercial-ShareAlike 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/). The full text is in [LICENSE](LICENSE).

- **Credit:** anything you share that is based on this project must credit both Cosmic Horizons by GHO__ST and Cosmic Horizons Bedrock, and link the license.
- **NonCommercial:** it cannot be sold or used commercially.
- **ShareAlike:** changed versions must be shared under CC BY-NC-SA 4.0 as well.

The universe data and textures in `assets/cosmos` are © 2026 GHO__ST and unmodified. They are installed as `mods/CosmicHorizonsBedrock/cosmos`. Several renderer files port Cosmic Horizons shaders. [The notice](assets/cosmos/NOTICE.md) lists both the files and the ported code. Deleting a body's texture swaps it for a generated surface. The `cosmos/universe` folder is required, and the mod won't load without it.

The mod links dynamically against MoreDimensions (LGPL-3.0) and LeviLamina, which keep their own licenses, as do Minecraft's assets.
