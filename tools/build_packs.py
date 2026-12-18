"""Builds Cosmic Horizons Bedrock's behavior and resource packs from the Cosmic Horizons source.

    python tools/build_packs.py <Cosmic Horizons checkout> [version]

Reads the Java mod's block registry, block classes, block states, models, loot tables, tags,
textures and English names, and writes Bedrock data-driven blocks and items to
assets/packs/behavior_packs/cosmos and assets/packs/resource_packs/cosmos. LeviLamina adds both
packs to every world (see README). Blocks whose shape has no plain Bedrock equivalent yet (
sculptures, quartz fragments, jagged slagslate, dust layers) are left out and listed at the end.

The textures and names are Cosmic Horizons' (CC BY-NC-SA 4.0, (c) GHO__ST); see
assets/cosmos/NOTICE.md.
"""
import gzip
import json
import os
import re
import shutil
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "assets", "packs")
BP = os.path.join(OUT, "behavior_packs", "cosmos")
RP = os.path.join(OUT, "resource_packs", "cosmos")
BP_UUID, BP_MODULE = "b47f2020-c3e4-45ea-b5d1-d0e772ebe99f", "9744ae13-c661-4629-bced-a3d184d572ea"
RP_UUID, RP_MODULE = "7412d98c-5834-4f28-bbbe-732ac01568fa", "9bd408fa-01e4-436f-a24b-9fd608945f51"
FORMAT = "1.21.70"

# Minecraft Java 1.20.1 block properties that Cosmic Horizons copies: hardness, blast resistance,
# sound, and whether the right tool is needed for drops.
VANILLA = {
    "STONE": (1.5, 6, "STONE", True), "DEEPSLATE": (3, 6, "DEEPSLATE", True), "DEEPSLATE_BRICKS": (3.5, 6, "DEEPSLATE_BRICKS", True),
    "DEEPSLATE_TILES": (3.5, 6, "DEEPSLATE_TILES", True), "BASALT": (1.25, 4.2, "BASALT", True), "COBBLESTONE": (2, 6, "STONE", True),
    "SAND": (0.5, 0.5, "SAND", False), "IRON_BLOCK": (5, 6, "METAL", True), "RAW_IRON_BLOCK": (5, 6, "STONE", True),
    "AMETHYST_BLOCK": (1.5, 1.5, "AMETHYST", True), "POINTED_DRIPSTONE": (1.5, 3, "POINTED_DRIPSTONE", False),
}
# Java SoundType to the Bedrock block sound of blocks.json.
SOUNDS = {
    "STONE": "stone", "SAND": "sand", "BASALT": "basalt", "DEEPSLATE": "deepslate", "DEEPSLATE_BRICKS": "deepslate_bricks",
    "DEEPSLATE_TILES": "deepslate_bricks", "POLISHED_DEEPSLATE": "polished_deepslate", "BONE_BLOCK": "bone_block", "GRAVEL": "gravel",
    "GLASS": "glass", "METAL": "metal", "AMETHYST": "amethyst_block", "TUFF": "tuff", "CALCITE": "calcite", "NETHER_BRICKS": "nether_brick",
    "NETHERRACK": "netherrack", "DRIPSTONE_BLOCK": "dripstone_block", "POINTED_DRIPSTONE": "pointed_dripstone", "COPPER": "copper",
    "MUD_BRICKS": "mud_bricks", "PACKED_MUD": "packed_mud", "ANCIENT_DEBRIS": "ancient_debris", "NETHERITE_BLOCK": "netherite",
    "LODESTONE": "lodestone", "CHAIN": "chain", "WOOD": "wood", "WOOL": "cloth", "SNOW": "snow", "POWDER_SNOW": "powder_snow",
    "NETHER_ORE": "nether_gold_ore", "NETHER_GOLD_ORE": "nether_gold_ore", "SCULK": "sculk", "SOUL_SAND": "soul_sand",
}
# Java MapColor to RGB.
MAP_COLORS = {
    "STONE": 0x707070, "DEEPSLATE": 0x646464, "COLOR_RED": 0x993333, "COLOR_ORANGE": 0xD87F33, "COLOR_BROWN": 0x664C33,
    "COLOR_GRAY": 0x4C4C4C, "COLOR_LIGHT_GRAY": 0x999999, "COLOR_BLACK": 0x191919, "ICE": 0xA0A0FF, "SNOW": 0xFFFFFF, "SAND": 0xF7E9A3,
    "METAL": 0xA7A7A7, "TERRACOTTA_RED": 0x8E3C2E, "TERRACOTTA_ORANGE": 0x9F5224, "TERRACOTTA_BROWN": 0x4C3223, "COLOR_PURPLE": 0x7F3FB2,
    "COLOR_YELLOW": 0xE5E533, "COLOR_CYAN": 0x4C7F99, "COLOR_BLUE": 0x334CB2, "COLOR_LIGHT_BLUE": 0x6699D8, "COLOR_GREEN": 0x667F33,
    "QUARTZ": 0xFFFCF5, "TERRACOTTA_WHITE": 0xD1B1A1, "TERRACOTTA_GRAY": 0x392923, "TERRACOTTA_BLACK": 0x251610, "NETHER": 0x700200,
}


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def write_json(path, value):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(value, f, indent=2)
        f.write("\n")


class Source:
    def __init__(self, checkout):
        self.main = os.path.join(checkout, "src", "main")
        self.generated = os.path.join(checkout, "src", "generated", "resources")
        self.java = os.path.join(self.main, "java", "net", "distant", "cosmos")
        self.assets = os.path.join(self.main, "resources", "assets", "cosmos")

    def resource(self, *parts):
        for root in (os.path.join(self.generated, *parts[:1]), os.path.join(self.main, "resources", *parts[:1])):
            path = os.path.join(root, *parts[1:])
            if os.path.exists(path):
                return path
        return None

    def json(self, *parts):
        path = self.resource(*parts)
        return json.loads(read(path)) if path else None

    def classes(self):
        """Java source text by top-level class name (the file name)."""
        found = {}
        for folder, _, files in os.walk(self.java):
            for name in files:
                if name.endswith(".java"):
                    found[name[:-5]] = read(os.path.join(folder, name))
        return found


def find_class(classes, outer, inner):
    """The source of a class and where its body starts, for Outer.Inner or a top-level class."""
    text = classes.get(outer)
    if text is None:
        return None
    if inner is None:
        return text, 0
    match = re.search(r"class\s+" + inner + r"\b", text)
    return (text, match.start()) if match else None


def constant(text, name):
    match = re.search(r"\b" + name + r"\s*=\s*([^;]+);", text)
    return match.group(1).strip() if match else name


def number(value):
    return float(value.rstrip("fFdD"))


def properties(source):
    """Name -> hardness, resistance, sound, needs tool, map colour, falls, from CosmosBlocks.java."""
    registry = read(os.path.join(source.java, "core", "registry", "CosmosBlocks.java"))
    classes = source.classes()
    result = {}
    for match in re.finditer(r"RegistryObject<Block>\s+\w+\s*=\s*(BLOCKS\.register|block|pillar)\((.*?)\);\s*$", registry, re.S | re.M):
        args = match.group(2)
        name = re.match(r'\s*"(\w+)"', args).group(1)
        entry = {"hardness": 1.5, "resistance": 6, "sound": "STONE", "tool": True, "color": None, "falls": False, "guess": True}
        vanilla = re.search(r"Blocks\.([A-Z_]+)", args)
        constructor = re.search(r"(\w+)\.(\w+)::new", args) or re.search(r"()(\w+)::new", args)
        found = None
        if constructor:
            found = find_class(classes, constructor.group(1), constructor.group(2)) if constructor.group(1) else find_class(classes, constructor.group(2), None)
        if vanilla and vanilla.group(1) in VANILLA:
            hardness, resistance, sound, tool = VANILLA[vanilla.group(1)]
            entry.update(hardness=hardness, resistance=resistance, sound=sound, tool=tool, guess=False)
        elif found:
            text, start = found
            body = text[start:]
            call = re.search(r"super\((.*?)\);", body, re.S)
            parts = [p.strip() for p in re.split(r",(?![^()]*\))", call.group(1))] if call else []
            if len(parts) >= 4 and parts[1].replace("SoundType.", "") != parts[1] or (len(parts) >= 4 and "SOUND" in parts[1]):
                outer = text
                color = constant(outer, parts[0]).replace("MapColor.", "")
                sound = constant(outer, parts[1]).replace("SoundType.", "")
                entry.update(hardness=number(constant(outer, parts[2])), resistance=number(constant(outer, parts[3])), sound=sound,
                             color=color, guess=False)
                base = re.search(r"extends\s+(\w+)", body).group(1)
                entry["falls"] = base == "CosmosGravityBlock"
                base_text = classes.get(base, "")
                entry["tool"] = "requiresCorrectToolForDrops" in base_text
            else:
                strength = re.search(r"strength\(([^,()]+),\s*([^()]+)\)", body)
                single = re.search(r"strength\(([^,()]+)\)", body)
                if strength:
                    entry.update(hardness=number(constant(text, strength.group(1).strip())), resistance=number(constant(text, strength.group(2).strip())),
                                 guess=False)
                elif single:  # strength(x) sets both, as in Java
                    value = number(constant(text, single.group(1).strip()))
                    entry.update(hardness=value, resistance=value, guess=False)
                sound = re.search(r"sound\(([\w.]+)\)", body)
                if sound:
                    entry["sound"] = constant(text, sound.group(1)).replace("SoundType.", "")
                color = re.search(r"mapColor\(([\w.]+)\)", body)
                if color:
                    entry["color"] = constant(text, color.group(1)).replace("MapColor.", "")
                entry["tool"] = "requiresCorrectToolForDrops" in body[:body.find("}") if "}" in body else len(body)]
        elif "copy(Blocks." in args and vanilla and vanilla.group(1) in VANILLA:
            hardness, resistance, sound, tool = VANILLA[vanilla.group(1)]
            entry.update(hardness=hardness, resistance=resistance, sound=sound, tool=tool, guess=False)
        result[name] = entry
    return result


def texture_name(reference):
    namespace, _, path = reference.partition(":") if ":" in reference else ("minecraft", "", reference)
    return namespace, path.split("/")[-1], path


class Packs:
    def __init__(self, source, terrain_blocks):
        self.source = source
        self.terrain = terrain_blocks
        self.textures = {}  # Bedrock key -> source PNG
        self.blocks_json = {"format_version": "1.21.40"}
        self.lang = {}
        self.items = set()
        self.skipped = []
        self.names = json.loads(read(os.path.join(source.assets, "lang", "en_us.json")))
        self.props = properties(source)
        self.mineable = {}
        for tool in ("pickaxe", "shovel", "axe", "hoe"):
            tag = source.json("data", "minecraft", "tags", "blocks", "mineable", tool + ".json")
            for value in (tag or {}).get("values", []):
                self.mineable.setdefault(value.split(":")[-1], []).append(tool)

    def texture(self, reference):
        namespace, name, path = texture_name(reference)
        if namespace != "cosmos":
            return None
        key = "cosmos_" + name
        png = os.path.join(self.source.assets, "textures", path + ".png")
        if not os.path.exists(png):
            return None
        self.textures[key] = png
        return key

    def model(self, reference):
        _, name, path = texture_name(reference)
        return self.source.json("assets", "cosmos", "models", path + ".json")

    def faces(self, model):
        """Bedrock material instances for a Java model, or None if it isn't a plain cube."""
        parent = (model.get("parent") or "").replace("minecraft:", "")
        textures = model.get("textures", {})
        render = {"minecraft:cutout": "alpha_test", "minecraft:translucent": "blend"}.get(model.get("render_type"), "opaque")
        if parent in ("block/cube_all", "block/glass", "block/leaves"):
            key = self.texture(textures.get("all", ""))
            return key and {"*": {"texture": key, "render_method": render}}
        if parent == "block/cube":
            result = {}
            for face in ("up", "down", "north", "south", "east", "west"):
                key = self.texture(textures.get(face, ""))
                if not key:
                    return None
                result[face] = {"texture": key, "render_method": render}
            result["*"] = result["north"]
            return result
        if parent in ("block/cube_column", "block/cube_column_horizontal"):
            side, end = self.texture(textures.get("side", "")), self.texture(textures.get("end", ""))
            return side and end and {"*": {"texture": side, "render_method": render}, "up": {"texture": end, "render_method": render},
                                     "down": {"texture": end, "render_method": render}}
        if parent == "block/template_glazed_terracotta":
            key = self.texture(textures.get("pattern", ""))
            return key and {"*": {"texture": key, "render_method": render}}
        return None

    # Default states where Java's first listed variant isn't the natural one to place.
    DEFAULT_STATES = {"vertical_direction": "up", "thickness": "tip", "position": "center", "layers": "1"}

    def resolve(self, reference):
        """A Java block model with its parents: (elements, textures, render type, first vanilla parent)."""
        elements, textures, render, vanilla = None, {}, None, None
        while reference:
            namespace, _, path = texture_name(reference)
            if namespace != "cosmos":
                vanilla = path
                break
            model = self.source.json("assets", "cosmos", "models", path + ".json")
            if model is None:
                break
            for key, value in model.get("textures", {}).items():
                textures.setdefault(key, value)
            if elements is None and "elements" in model:
                elements = model["elements"]
            render = render or model.get("render_type")
            reference = model.get("parent")
        if elements is None and vanilla and vanilla.startswith("block/snow_height"):
            height = int(vanilla[len("block/snow_height"):])
            elements = [{"from": [0, 0, 0], "to": [16, height, 16],
                         "faces": {face: {"texture": "#texture"} for face in ("down", "up", "north", "south", "west", "east")}}]
        if elements is None and vanilla in ("block/cube_all", "block/cube"):
            elements = [{"from": [0, 0, 0], "to": [16, 16, 16],
                         "faces": {face: {"texture": "#all" if vanilla == "block/cube_all" else "#" + face}
                                   for face in ("down", "up", "north", "south", "west", "east")}}]
        return elements, textures, render, vanilla

    def texture_of(self, textures, value):
        for _ in range(8):
            if not value.startswith("#"):
                break
            value = textures.get(value[1:], "")
        return self.texture(value) if value else None

    def element_geometry(self, reference, elements, textures):
        """Bedrock geometry for Java model elements (as Blockbench converts them: x mirrored, block
        centred on x and z), its material instance names and its bounding box in Java units."""
        identifier = "geometry.cosmos." + texture_name(reference)[2].split("/")[-1]
        cubes, materials = [], []
        low, high = [16.0] * 3, [0.0] * 3
        for element in elements:
            fx, fy, fz = element["from"]
            tx, ty, tz = element["to"]
            for i in range(3):
                low[i] = max(0.0, min(low[i], element["from"][i]))
                high[i] = min(16.0, max(high[i], element["to"][i]))
            cube = {"origin": [8 - tx, fy, fz - 8], "size": [tx - fx, ty - fy, tz - fz], "uv": {}}
            rotation = element.get("rotation")
            if rotation and rotation.get("angle"):
                ox, oy, oz = rotation["origin"]
                angle = rotation["angle"]
                cube["pivot"] = [8 - ox, oy, oz - 8]
                cube["rotation"] = {"x": [-angle, 0, 0], "y": [0, -angle, 0], "z": [0, 0, angle]}[rotation["axis"]]
            for face, data in element.get("faces", {}).items():
                key = self.texture_of(textures, data.get("texture", ""))
                if not key:
                    continue
                uv = data.get("uv") or {
                    "up": [fx, fz, tx, tz], "down": [fx, 16 - tz, tx, 16 - fz],
                    "north": [16 - tx, 16 - ty, 16 - fx, 16 - fy], "south": [fx, 16 - ty, tx, 16 - fy],
                    "west": [fz, 16 - ty, tz, 16 - fy], "east": [16 - tz, 16 - ty, 16 - fz, 16 - fy]}[face]
                mapping = {"uv": [uv[0], uv[1]], "uv_size": [uv[2] - uv[0], uv[3] - uv[1]], "material_instance": key}
                if data.get("rotation"):
                    mapping["uv_rotation"] = data["rotation"]
                cube["uv"][face] = mapping
                if key not in materials:
                    materials.append(key)
            cubes.append(cube)
        write_json(os.path.join(RP, "models", "blocks", "cosmos", identifier.split(".")[-1] + ".geo.json"), {
            "format_version": "1.21.0", "minecraft:geometry": [{
                "description": {"identifier": identifier, "texture_width": 16, "texture_height": 16},
                "bones": [{"name": "block", "pivot": [0, 0, 0], "cubes": cubes}]}]})
        return identifier, materials, (low, high)

    def shaped_block(self, name, variants, description, components):
        """A block drawn from Java model elements (or the dripstone cross), one permutation per variant."""
        properties = {}
        for key in variants:
            for part in key.split(","):
                if part:
                    prop, value = part.split("=")
                    properties.setdefault(prop, [])
                    if value not in properties[prop]:
                        properties[prop].append(value)
        horizontal = list(properties) == ["facing"] and set(properties["facing"]) <= {"north", "south", "east", "west"}
        if properties and not horizontal:
            states = {}
            for prop, values in properties.items():
                default = self.DEFAULT_STATES.get(prop)
                if default in values:
                    values = [default] + [v for v in values if v != default]
                states["cosmos:" + prop] = [int(v) for v in values] if all(v.isdigit() for v in values) else values
            description["states"] = states
        elif horizontal:
            description["traits"] = {"minecraft:placement_direction": {"enabled_states": ["minecraft:cardinal_direction"]}}
        permutations = []
        for key, variant in variants.items():
            variant = variant[0] if isinstance(variant, list) else variant
            elements, textures, render, vanilla = self.resolve(variant["model"])
            method = {"minecraft:cutout": "alpha_test", "cutout": "alpha_test", "minecraft:translucent": "blend"}.get(render, "alpha_test")
            if elements is None and vanilla == "block/pointed_dripstone":
                texture = self.texture_of(textures, "#cross")
                if not texture:
                    return None
                geometry, materials, bounds = "geometry.cosmos.cross", {"*": {"texture": texture, "render_method": "alpha_test",
                                                                           "face_dimming": False, "ambient_occlusion": False}}, ([5, 0, 5], [11, 16, 11])
            elif elements:
                geometry, names, bounds = self.element_geometry(variant["model"], elements, textures)
                if not names:
                    return None
                materials = {key_: {"texture": key_, "render_method": method} for key_ in names}
                materials["*"] = materials[names[0]]
            else:
                return None
            low, high = bounds
            box = {"origin": [8 - high[0], low[1], low[2] - 8], "size": [max(high[0] - low[0], 1), max(high[1] - low[1], 1), max(high[2] - low[2], 1)]}
            perm = {"minecraft:geometry": geometry, "minecraft:material_instances": materials,
                    "minecraft:selection_box": box, "minecraft:collision_box": box}
            layers = dict(part.split("=") for part in key.split(",") if part).get("layers")
            if layers:  # SnowLayerBlock: you sink one layer in; a single layer doesn't block.
                height = (int(layers) - 1) * 2
                perm["minecraft:collision_box"] = dict(box, size=[box["size"][0], height, box["size"][2]]) if height else False
            if variant.get("y"):
                perm["minecraft:transformation"] = {"rotation": [0, (-variant["y"]) % 360, 0]}
            values = dict(part.split("=") for part in key.split(",") if part)
            if not values:
                components.update(perm)
                continue
            if horizontal:
                condition = "q.block_state('minecraft:cardinal_direction') == '%s'" % values["facing"]
            else:
                condition = " && ".join("q.block_state('cosmos:%s') == %s" % (p, v if v.isdigit() else "'%s'" % v) for p, v in values.items())
            permutations.append({"condition": condition, "components": perm})
        if permutations:
            components.update(permutations[0]["components"])
        components["minecraft:light_dampening"] = 0
        return permutations

    # ---- Flag (FlagBlock, FlagTopBlock, FlagFrame, FlagRenderer) ---------------------------------
    # A two-block pole on a 4x4 base standing out of the face it was placed on, in one of the 16
    # cells of that face, with a waving cloth. Bedrock blocks cannot animate, so the pole is two
    # blocks (cosmos:flag with the base and cosmos:flag_top) with a permutation per facing and cell,
    # and the cloth is a small entity (cosmos:flag_cloth) whose bones wave as FlagRenderer's rows
    # do. The mod picks the facing, cell and turn when a flag is placed, adds the top and the cloth,
    # puts banners on and takes them off, and clears it all away again (src/integration/minecraft/
    # Flags.cpp). Facings are numbered as Minecraft's (down, up, north, south, west, east); 6 is the
    # pose the item shows in the inventory, which a placed flag only has until the mod turns it.
    FACINGS = ("down", "up", "north", "south", "west", "east")
    STEPS = ((0, -1, 0), (0, 1, 0), (0, 0, -1), (0, 0, 1), (-1, 0, 0), (1, 0, 0))
    # DyeColor in Java order, with its textureDiffuseColors.
    DYES = (("white", 0xF9FFFE), ("orange", 0xF9801D), ("magenta", 0xC74EBD), ("light_blue", 0x3AB3DA), ("yellow", 0xFED83D),
            ("lime", 0x80C71F), ("pink", 0xF38BAA), ("gray", 0x474F52), ("light_gray", 0x9D9D97), ("cyan", 0x169C9C),
            ("purple", 0x8932B8), ("blue", 0x3C44AA), ("brown", 0x835432), ("green", 0x5E7C16), ("red", 0xB02E26), ("black", 0x1D1D21))

    @staticmethod
    def to_block(facing, a, b, d):
        """FlagBlock.toBlock: surface pixels (a, b along the face, d out of it) to block pixels."""
        return ((a, 16 - d, b), (a, d, b), (a, b, 16 - d), (a, b, d), (16 - d, b, a), (d, b, a))[facing]

    def flag_textures(self):
        """The pole texture with the pole's side strips also laid on their side (Bedrock block faces
        cannot turn their uv), the item's cloth, and a cloth per dye colour for the entity."""
        from PIL import Image
        pole = Image.open(os.path.join(self.source.assets, "textures", "block", "flag.png")).convert("RGBA")
        out = Image.new("RGBA", (64, 32))
        out.paste(pole, (0, 0))
        for i in range(30):  # POLE_SIDE {0, 0, 2, 30} turned: 30 wide, 2 tall at (32, 0).
            for j in range(2):
                out.putpixel((32 + i, j), pole.getpixel((j, i)))
        for i in range(4):  # BASE_SIDE {6, 0, 10, 2} turned: 2 wide, 4 tall at (32, 4).
            for j in range(2):
                out.putpixel((32 + j, 4 + i), pole.getpixel((6 + i, j)))
        out.save(os.path.join(RP, "textures", "blocks", "cosmos", "flag_pole.png"))
        self.textures["cosmos_flag_pole"] = None

        def cloth(color, width, height):
            # The banner base under its base colour: the dye with a faint weave and a darker hem.
            image = Image.new("RGBA", (width, height))
            r0, g0, b0 = color >> 16, (color >> 8) & 255, color & 255
            for x in range(width):
                for y in range(height):
                    weave = 0.93 + 0.07 * (((x * 7 + y * 13) ^ (x * y)) % 5) / 4
                    if y in (0, height - 1) or x % (width // 2 if width > 16 else width) in (0, (width // 2 if width > 16 else width) - 1):
                        weave *= 0.82
                    image.putpixel((x, y), (int(r0 * weave), int(g0 * weave), int(b0 * weave), 255))
            return image
        cloth(self.DYES[0][1], 16, 8).save(os.path.join(RP, "textures", "blocks", "cosmos", "flag_cloth.png"))
        self.textures["cosmos_flag_cloth"] = None
        folder = os.path.join(RP, "textures", "entity", "cosmos")
        os.makedirs(folder, exist_ok=True)
        for name, color in self.DYES:
            cloth(color, 32, 8).save(os.path.join(folder, "flag_cloth_%s.png" % name))

    def pole_cube(self, facing, upper, a0, b0, d0, a1, b1, d1, side, top, bottom):
        """One box of the pole (surface pixels) as a Bedrock cube in the lower or upper block, with
        its faces' uvs in the 64x32 pole texture. `side` is (u, v) of the side strip and whether it
        runs along the pole; top and bottom are (u, v, size) or None."""
        p, q = self.to_block(facing, a0, b0, d0), self.to_block(facing, a1, b1, d1)
        shift = [16 * s if upper else 0 for s in self.STEPS[facing]]
        lo = [min(p[i], q[i]) - shift[i] for i in range(3)]
        hi = [max(p[i], q[i]) - shift[i] for i in range(3)]
        cube = {"origin": [8 - hi[0], lo[1], lo[2] - 8], "size": [hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]], "uv": {}}
        axis = (1, 1, 2, 2, 0, 0)[facing]
        length, width = d1 - d0, a1 - a0
        for face, normal in (("up", 1), ("down", 1), ("north", 2), ("south", 2), ("east", 0), ("west", 0)):
            if normal == axis:
                end = top if (face == self.FACINGS[facing]) else bottom
                if end:
                    cube["uv"][face] = {"uv": [end[0], end[1]], "uv_size": [end[2], end[2]]}
                continue
            # Side faces: the texture's v runs up the world on walls and along z on floors.
            along_v = (axis == 1) if face not in ("up", "down") else (axis == 2)
            (u, v), turned = side
            if along_v:
                cube["uv"][face] = {"uv": [u, v], "uv_size": [width, length]}
            else:
                cube["uv"][face] = {"uv": [turned[0], turned[1]], "uv_size": [length, width]}
        return cube, lo, hi

    def flag(self):
        self.flag_textures()
        base_side = ((6, 0), (32, 4))
        geometries, lower_perms, upper_perms = [], [], []

        def box(lo, hi):
            return {"origin": [8 - hi[0], lo[1], lo[2] - 8], "size": [max(hi[i] - lo[i], 1) for i in range(3)]}

        for facing in range(6):
            for cell in range(16):
                a, b = (cell & 3) * 4, (cell >> 2) * 4
                base, blo, bhi = self.pole_cube(facing, False, a, b, 0, a + 4, b + 4, 2, base_side, (2, 4, 4), (2, 0, 4))
                # The pole's side strip from the tip (v 0) down to the base (v 30).
                rod, rlo, rhi = self.pole_cube(facing, False, a + 1, b + 1, 2, a + 3, b + 3, 16, ((0, 16), (32 + 16, 0)), None, None)
                top, tlo, thi = self.pole_cube(facing, True, a + 1, b + 1, 16, a + 3, b + 3, 32, ((0, 0), (32, 0)), (6, 2, 2), None)
                name = "%s_%d" % (self.FACINGS[facing], cell)
                for part, cubes in (("flag", [base, rod]), ("flag_top", [top])):
                    geometries.append({"description": {"identifier": "geometry.cosmos.%s_%s" % (part, name), "texture_width": 64, "texture_height": 32},
                                       "bones": [{"name": "pole", "pivot": [0, 0, 0], "cubes": cubes}]})
                condition = "q.block_state('cosmos:facing') == %d && q.block_state('cosmos:cell') == %d" % (facing, cell)
                lower_box = box([min(blo[i], rlo[i]) for i in range(3)], [max(bhi[i], rhi[i]) for i in range(3)])
                upper_box = box(tlo, thi)
                lower_perms.append({"condition": condition, "components": {
                    "minecraft:geometry": "geometry.cosmos.flag_" + name, "minecraft:selection_box": lower_box, "minecraft:collision_box": lower_box}})
                upper_perms.append({"condition": condition, "components": {
                    "minecraft:geometry": "geometry.cosmos.flag_top_" + name, "minecraft:selection_box": upper_box, "minecraft:collision_box": upper_box}})
        # The inventory pose: an upright pole to one side with a little white cloth.
        base, _, _ = self.pole_cube(1, False, 1, 6, 0, 5, 10, 2, base_side, (2, 4, 4), (2, 0, 4))
        rod, _, _ = self.pole_cube(1, False, 2, 7, 2, 4, 9, 16, ((0, 0), (32, 0)), (6, 2, 2), None)
        cloth = {"origin": [8 - 16, 8.5, 0], "size": [12, 7, 0], "uv": {
            face: {"uv": [0, 0], "uv_size": [64, 32], "material_instance": "cloth"} for face in ("north", "south")}}
        geometries.append({"description": {"identifier": "geometry.cosmos.flag_item", "texture_width": 64, "texture_height": 32},
                           "bones": [{"name": "pole", "pivot": [0, 0, 0], "cubes": [base, rod, cloth]}]})
        item_box = {"origin": [8 - 5, 0, 6 - 8], "size": [4, 16, 4]}
        lower_perms.append({"condition": "q.block_state('cosmos:facing') == 6", "components": {
            "minecraft:geometry": "geometry.cosmos.flag_item", "minecraft:selection_box": item_box, "minecraft:collision_box": item_box}})
        write_json(os.path.join(RP, "models", "blocks", "cosmos", "flag.geo.json"), {"format_version": "1.21.0", "minecraft:geometry": geometries})

        materials = {"*": {"texture": "cosmos_flag_pole", "render_method": "alpha_test"},
                     "cloth": {"texture": "cosmos_flag_cloth", "render_method": "opaque"}}
        props = self.props["flag"]
        for name, perms, facings, category in (("flag", lower_perms, list(range(7)), "items"), ("flag_top", upper_perms, list(range(6)), "none")):
            # The item pose (6) comes first: it is the default state, which the inventory shows.
            states = {"cosmos:facing": facings[-1:] + facings[:-1] if name == "flag" else facings, "cosmos:cell": list(range(16))}
            components = dict(perms[-1 if name == "flag" else 0]["components"])
            components.update({
                "minecraft:material_instances": materials,
                "minecraft:destructible_by_mining": {"seconds_to_destroy": props["hardness"]},
                "minecraft:destructible_by_explosion": {"explosion_resistance": props["resistance"]},
                "minecraft:loot": "loot_tables/blocks/cosmos/%s.json" % name,
                "minecraft:light_dampening": 0,
                "minecraft:map_color": "#%06x" % MAP_COLORS["METAL"],
            })
            write_json(os.path.join(BP, "blocks", name + ".json"), {"format_version": FORMAT, "minecraft:block": {
                "description": {"identifier": "cosmos:" + name, "menu_category": {"category": category}, "states": states},
                "components": components, "permutations": perms}})
            self.blocks_json["cosmos:" + name] = {"sound": "metal"}
            self.lang["tile.cosmos:%s.name" % name] = self.names.get("block.cosmos." + name, "Flag")
        # The lower half drops the flag; when the top is broken the mod drops it, so an explosion
        # that takes both halves cannot drop two.
        write_json(os.path.join(BP, "loot_tables", "blocks", "cosmos", "flag_top.json"), {"pools": []})
        write_json(os.path.join(BP, "loot_tables", "blocks", "cosmos", "flag.json"),
                   {"pools": [{"rolls": 1, "entries": [{"type": "item", "name": "cosmos:flag", "weight": 1}]}]})
        self.flag_cloth()

    def flag_cloth(self):
        """cosmos:flag_cloth: FlagRenderer's cloth, 16 pixels out from the pole and 8 across, in 8
        rows that bend as its waves (clothShape) and the bounce after placing (FlagBlockEntity's
        kick) say. The mod sets three numbers on it with events: variant is the banner (0 none, 1-16
        a dye in Java order plus one), mark_variant the pose (0-15 an upright pole's turn, 16-19 a
        pole on its side facing north, south, east or west) and skin_id the wind (level * 16 +
        cell: level 3 overworld, 2 nether and end, 1 Mars, 0 none)."""
        groups, events = {}, {}
        for prefix, component, count in (("color", "minecraft:variant", 17), ("pose", "minecraft:mark_variant", 20), ("seed", "minecraft:skin_id", 64)):
            names = ["cosmos:%s_%d" % (prefix, i) for i in range(count)]
            for i, group in enumerate(names):
                groups[group] = {component: {"value": i}}
                events[group] = {"add": {"component_groups": [group]}, "remove": {"component_groups": [g for g in names if g != group]}}
        write_json(os.path.join(BP, "entities", "flag_cloth.json"), {"format_version": "1.21.0", "minecraft:entity": {
            "description": {"identifier": "cosmos:flag_cloth", "is_spawnable": False, "is_summonable": True},
            "component_groups": groups,
            "components": {
                "minecraft:type_family": {"family": ["cosmos_flag_cloth", "inanimate"]},
                "minecraft:collision_box": {"width": 0.01, "height": 0.01},
                "minecraft:physics": {"has_gravity": False, "has_collision": False},
                "minecraft:pushable": {"is_pushable": False, "is_pushable_by_piston": False},
                "minecraft:damage_sensor": {"triggers": [{"cause": "all", "deals_damage": "no"}]},
                "minecraft:knockback_resistance": {"value": 1.0},
                "minecraft:health": {"value": 1, "max": 1},
                "minecraft:fire_immune": {},
                "minecraft:persistent": {},
            },
            "events": events}})
        # Bones: turn (about up) and tilt (onto its side), then a chain of eight 2-pixel rows from
        # 0.9 pixels out of the pole (FlagFrame.START), each turned by its bend.
        bones = [{"name": "turn", "pivot": [0, 0, 0]}, {"name": "tilt", "parent": "turn", "pivot": [0, 0, 0]}]
        for j in range(8):
            x = 0.9 + 2 * j
            bones.append({"name": "row%d" % j, "parent": "row%d" % (j - 1) if j else "tilt", "pivot": [x, 0, 0], "cubes": [{
                "origin": [x, -4, 0], "size": [2, 8, 0],
                "uv": {"south": {"uv": [2 * j, 0], "uv_size": [2, 8]}, "north": {"uv": [30 - 2 * j, 0], "uv_size": [2, 8]}}}]})
        write_json(os.path.join(RP, "models", "entity", "cosmos", "flag_cloth.geo.json"), {"format_version": "1.16.0", "minecraft:geometry": [{
            "description": {"identifier": "geometry.cosmos.flag_cloth", "texture_width": 32, "texture_height": 8,
                            "visible_bounds_width": 3, "visible_bounds_height": 3, "visible_bounds_offset": [0, 0, 0]},
            "bones": bones}]})
        deg = "57.29578"
        script = [
            "v.s = q.life_time;",
            "v.mv = q.mark_variant;",
            "v.side = v.mv >= 16;",
            "v.alpha = v.side ? (v.mv == 16 ? 0 : (v.mv == 17 ? 180 : (v.mv == 18 ? 90 : -90))) : v.mv * 22.5;",
            "v.tilt = v.side ? -90 : 0;",
            "v.level = math.floor(q.skin_id / 16);",
            "v.wind = v.level >= 3 ? 1 : v.level * 0.25;",
            "v.seed = math.mod(q.skin_id, 16) * 1.7;",
            "v.x = q.position(0);",
            "v.z = q.position(2);",
            # FlagBlockEntity.wind: a slowly turning wind with gusts.
            "v.dir = 0.9 * math.sin((v.s * 0.11 + v.x * 0.021) * %s) + 0.6 * math.sin((v.s * 0.047 + v.z * 0.033 + 1.3) * %s) + 0.4;" % (deg, deg),
            "v.gust = math.clamp(0.55 + 0.3 * math.sin((v.s * 0.31 + v.x * 0.13 + v.z * 0.09) * %s) + 0.2 * math.sin((v.s * 0.73 + v.x * 0.05 - v.z * 0.11) * %s), 0.05, 1.2);" % (deg, deg),
            # Wind along the cloth's front bellies it out (only upright cloths face sideways).
            "v.belly = v.side ? 0 : 0.6 * v.wind * v.gust * (math.sin(v.dir * %s) * math.cos(v.alpha) - math.cos(v.dir * %s) * math.sin(v.alpha));" % (deg, deg),
            "v.amp = 0.55 + 0.8 * v.wind * v.gust;",
            # The bounce after placing: the cloth chain's first mode, rung by a kick of 10 and dying out.
            "v.kick = 2.5 * math.sin(v.s * 243.5) * math.exp(v.s * -0.45);",
        ]
        for j in range(9):
            r = j / 8.0
            strip = r * 19
            script.append(("v.d%d = %.5f * (v.amp * (math.sin((v.s * 4 - %.5f + v.seed) * %s) + 0.25 * math.sin((v.s * 6.5 - %.5f + v.seed * 2.1) * %s))"
                           " + v.belly) + %.5f * v.kick;") % (j, r ** 1.3, strip * 0.38, deg, strip * 0.7, deg, r))
        for j in range(8):
            script.append("v.g%d = math.atan2(v.d%d - v.d%d, 2);" % (j, j + 1, j))
        animation = {"turn": {"rotation": [0, "v.alpha - q.body_y_rotation", 0]}, "tilt": {"rotation": ["v.tilt", 0, 0]}}
        for j in range(8):
            animation["row%d" % j] = {"rotation": [0, "v.g%d" % j if j == 0 else "v.g%d - v.g%d" % (j, j - 1), 0]}
        write_json(os.path.join(RP, "animations", "cosmos_flag_cloth.animation.json"), {"format_version": "1.8.0", "animations": {
            "animation.cosmos.flag_cloth.wave": {"loop": True, "bones": animation}}})
        write_json(os.path.join(RP, "render_controllers", "cosmos_flag_cloth.render_controllers.json"), {"format_version": "1.8.0", "render_controllers": {
            "controller.render.cosmos.flag_cloth": {
                "arrays": {"textures": {"Array.cloth": ["Texture.%s" % name for name, _ in self.DYES]}},
                "geometry": "Geometry.default", "materials": [{"*": "Material.default"}],
                "textures": ["Array.cloth[math.max(0, q.variant - 1)]"]}}})
        write_json(os.path.join(RP, "entity", "flag_cloth.entity.json"), {"format_version": "1.10.0", "minecraft:client_entity": {"description": {
            "identifier": "cosmos:flag_cloth", "materials": {"default": "entity_alphatest"},
            "textures": {name: "textures/entity/cosmos/flag_cloth_" + name for name, _ in self.DYES},
            "geometry": {"default": "geometry.cosmos.flag_cloth"},
            "scripts": {"pre_animation": script, "animate": ["wave"]},
            "animations": {"wave": "animation.cosmos.flag_cloth.wave"},
            "render_controllers": ["controller.render.cosmos.flag_cloth"]}}})
        self.lang["entity.cosmos:flag_cloth.name"] = "Flag"

    def block(self, name, state):
        if name == "flag":
            self.flag()
            return "cosmos:flag"
        if name == "flag_top":
            return "cosmos:flag_top"
        props = self.props.get(name)
        if props is None:
            self.skipped.append(name + " (not in the block registry)")
            return
        variants = state.get("variants")
        if not variants:
            self.skipped.append(name + " (multipart)")
            return
        keys = list(variants)
        first = variants[keys[0]]
        first = first[0] if isinstance(first, list) else first
        model = self.model(first["model"])
        if model is None:
            self.skipped.append(name + " (no model)")
            return
        identifier = "cosmos:" + name
        components = {
            "minecraft:destructible_by_mining": {"seconds_to_destroy": props["hardness"]},
            "minecraft:destructible_by_explosion": {"explosion_resistance": props["resistance"]},
            "minecraft:loot": "loot_tables/blocks/cosmos/" + name + ".json",
        }
        if props["color"] in MAP_COLORS:
            components["minecraft:map_color"] = "#%06x" % MAP_COLORS[props["color"]]
        for tool in self.mineable.get(name, []):
            components["tag:minecraft:is_" + tool + "_item_destructible"] = {}
        description = {"identifier": identifier, "menu_category": {"category": "nature" if identifier in self.terrain else "construction"}}
        permutations = []
        state_names = sorted({part.split("=")[0] for key in keys for part in key.split(",") if part})
        parent = (model.get("parent") or "").replace("minecraft:", "")

        if parent == "block/cross" and state_names == ["facing", "part"]:
            # Basalt spike: a cross, pointing up or down, one or two blocks long.
            description["states"] = {"cosmos:facing": ["up", "down"], "cosmos:part": ["single", "lower", "upper"]}
            components["minecraft:geometry"] = "geometry.cosmos.cross"
            components["minecraft:collision_box"] = {"origin": [-3, 0, -3], "size": [6, 16, 6]}
            components["minecraft:selection_box"] = {"origin": [-3, 0, -3], "size": [6, 16, 6]}
            components["minecraft:light_dampening"] = 0
            for key, variant in variants.items():
                values = dict(part.split("=") for part in key.split(","))
                texture = self.texture(self.model(variant["model"])["textures"]["cross"])
                permutations.append({
                    "condition": "q.block_state('cosmos:facing') == '%s' && q.block_state('cosmos:part') == '%s'" % (values["facing"], values["part"]),
                    "components": {"minecraft:material_instances": {"*": {"texture": texture, "render_method": "alpha_test", "face_dimming": False,
                                                                          "ambient_occlusion": False}}},
                })
            components["minecraft:material_instances"] = permutations[0]["components"]["minecraft:material_instances"]
        else:
            faces = self.faces(model)
            if faces is None:
                shaped = self.shaped_block(name, variants, description, components)
                if shaped is None:
                    self.skipped.append("%s (model %s)" % (name, parent or first["model"]))
                    return
                permutations = shaped
                faces = {}
            if faces:
                components["minecraft:geometry"] = "minecraft:geometry.full_block"
                components["minecraft:material_instances"] = faces
            if any(face["render_method"] != "opaque" for face in faces.values()):
                components["minecraft:light_dampening"] = 0
            if not faces:
                pass
            elif state_names == ["axis"]:
                # Pillars: lie along the axis of the face they were placed against.
                description["traits"] = {"minecraft:placement_position": {"enabled_states": ["minecraft:block_face"]}}
                permutations = [
                    {"condition": "q.block_state('minecraft:block_face') == 'east' || q.block_state('minecraft:block_face') == 'west'",
                     "components": {"minecraft:transformation": {"rotation": [0, 0, 90]}}},
                    {"condition": "q.block_state('minecraft:block_face') == 'north' || q.block_state('minecraft:block_face') == 'south'",
                     "components": {"minecraft:transformation": {"rotation": [90, 0, 0]}}},
                ]
            elif state_names == ["facing"]:
                description["traits"] = {"minecraft:placement_direction": {"enabled_states": ["minecraft:cardinal_direction"]}}
                permutations = [{"condition": "q.block_state('minecraft:cardinal_direction') == '%s'" % facing,
                                 "components": {"minecraft:transformation": {"rotation": [0, angle, 0]}}}
                                for facing, angle in (("north", 0), ("west", 90), ("south", 180), ("east", 270))]
            elif state_names:
                self.skipped.append("%s (states %s)" % (name, ",".join(state_names)))
                return
        block = {"format_version": FORMAT, "minecraft:block": {"description": description, "components": components}}
        if permutations:
            block["minecraft:block"]["permutations"] = permutations
        write_json(os.path.join(BP, "blocks", name + ".json"), block)
        self.blocks_json[identifier] = {"sound": SOUNDS.get(props["sound"], "stone")}
        self.lang["tile.%s.name" % identifier] = self.names.get("block.cosmos." + name, name.replace("_", " ").title())
        self.loot(name, props)
        return identifier

    def loot(self, name, props):
        table = self.source.json("data", "cosmos", "loot_tables", "blocks", name + ".json") or {
            "pools": [{"rolls": 1, "entries": [{"type": "minecraft:item", "name": "cosmos:" + name}]}]}
        pools = []
        for pool in table.get("pools", []):
            entries = []
            for entry in pool.get("entries", []):
                if entry.get("type") == "minecraft:alternatives":
                    # Silk touch picks the block itself, which Bedrock does on its own; keep the
                    # usual drop.
                    children = [child for child in entry["children"] if not any(c.get("condition") == "minecraft:match_tool"
                                                                                  for c in child.get("conditions", []))]
                    entry = children[0] if children else entry["children"][-1]
                if entry.get("type") != "minecraft:item":
                    continue
                item = entry["name"]
                functions = []
                for function in entry.get("functions", []):
                    if function.get("function") == "minecraft:set_count":
                        count = function["count"]
                        functions.append({"function": "set_count",
                                          "count": count if isinstance(count, (int, float)) else {"min": count["min"], "max": count["max"]}})
                out = {"type": "item", "name": item, "weight": 1}
                if functions:
                    out["functions"] = functions
                entries.append(out)
                if item.startswith("cosmos:"):
                    self.items.add(item.split(":")[1])
            if not entries:
                continue
            rolls = pool.get("rolls", 1)
            out = {"rolls": int(rolls) if isinstance(rolls, (int, float)) else {"min": rolls["min"], "max": rolls["max"]}, "entries": entries}
            if props["tool"] and self.mineable.get(name):
                out["conditions"] = [{"condition": "match_tool", "minecraft:match_tool_filter_any": ["minecraft:is_" + self.mineable[name][0]]}]
            pools.append(out)
        write_json(os.path.join(BP, "loot_tables", "blocks", "cosmos", name + ".json"), {"pools": pools})

    def item(self, name, components, icon=None, category="items"):
        """One cosmos:<name> item, its icon copied from textures/item/<icon or name>.png."""
        icon = icon or name
        png = os.path.join(self.source.assets, "textures", "item", icon + ".png")
        if not os.path.exists(png):
            self.skipped.append("item %s (no texture)" % name)
            return False
        shutil.copyfile(png, os.path.join(RP, "textures", "items", "cosmos", icon + ".png"))
        self.item_textures["texture_data"]["cosmos_" + icon] = {"textures": "textures/items/cosmos/" + icon}
        write_json(os.path.join(BP, "items", name + ".json"), {"format_version": FORMAT, "minecraft:item": {
            "description": {"identifier": "cosmos:" + name, "menu_category": {"category": category}},
            "components": dict({"minecraft:icon": "cosmos_" + icon, "minecraft:display_name": {"value": "item.cosmos.%s.name" % name}}, **components)}})
        self.defined.add("cosmos:" + name)
        return True

    def write_items(self, blocks):
        self.item_textures = {"resource_pack_name": "cosmos", "texture_name": "atlas.items", "texture_data": {}}
        self.defined = set(blocks)
        # Plain materials: loot drops plus the ingots and quartz the recipes use.
        for name in sorted(self.items | {"steel_ingot", "titanium_ingot", "nickel_ingot", "charged_quartz"}):
            if "cosmos:" + name in blocks:
                continue
            if self.item(name, {}):
                self.lang["item.cosmos.%s.name" % name] = self.names.get("item.cosmos." + name, name.replace("_", " ").title())
        self.special_items()
        write_json(os.path.join(RP, "textures", "item_texture.json"), self.item_textures)

    def special_items(self):
        name = lambda key: self.names.get(key, key.split(".")[-1].replace("_", " ").title())
        # MarshmallowItem: nutrition 2, saturation modifier 0.5, always edible.
        food = {"minecraft:food": {"nutrition": 2, "saturation_modifier": 0.5, "can_always_eat": True},
                "minecraft:use_animation": "eat", "minecraft:use_modifiers": {"use_duration": 1.6, "movement_modifier": 0.35}}
        if self.item("marshmallow", food, category="equipment"):
            self.lang["item.cosmos.marshmallow.name"] = name("item.cosmos.marshmallow")
        # RoastingStickItem: stacks to 1; using it puts a marshmallow from the inventory on it (native).
        if self.item("roasting_stick", {"minecraft:max_stack_size": 1}, category="equipment"):
            self.lang["item.cosmos.roasting_stick.name"] = name("item.cosmos.roasting_stick")
        # MarshmallowOnAStickItem keeps its roast in NBT and picks a model per stage. Bedrock items
        # can't change icon from data, so each stage is its own item; native code roasts them and
        # applies the stage's effects when eaten (perfect shares golden's icon, as in Java).
        for stage, icon in (("raw", "raw"), ("toasted", "toasted"), ("gooey", "gooey"), ("golden", "golden"),
                            ("perfect", "golden"), ("charred", "charred"), ("flaming", "flaming")):
            item = "marshmallow_on_a_stick_" + stage
            components = dict(food)
            components["minecraft:max_stack_size"] = 1
            components["minecraft:food"] = dict(food["minecraft:food"], using_converts_to="cosmos:roasting_stick")
            if self.item(item, components, icon="marshmallow_on_a_stick_%s_gui" % icon, category="equipment"):
                self.lang["item.cosmos.%s.name" % item] = "%s (%s)" % (name("item.cosmos.marshmallow_on_a_stick"),
                                                                       name("cosmos.marshmallow.roastedness." + stage))
        # Throwables (SteelBallItem, BlackholeGrenadeItem, BlastChargeItem): thrown like snowballs as
        # projectiles drawn with their item icon. Steel balls bounce and drop back as items, blast
        # charges stick and go off after 3 seconds (power 4.25, ChargeBlast), setting off charges
        # nearby; the grenade's black hole is native.
        throwables = ["steel_ball_" + c for c in ("white", "red", "orange", "yellow", "green", "cyan", "blue", "magenta", "pink")]
        for item in throwables + ["blackhole_grenade", "blast_charge"]:
            components = {"minecraft:max_stack_size": 16,
                          "minecraft:throwable": {"do_swing_animation": True, "launch_power_scale": 1.0, "max_launch_power": 1.0},
                          "minecraft:projectile": {"projectile_entity": "cosmos:" + item, "minimum_critical_power": 1.0}}
            if self.item(item, components, category="equipment"):
                self.lang["item.cosmos.%s.name" % item] = name("item.cosmos." + item)
                self.lang["entity.cosmos:%s.name" % item] = name("item.cosmos." + item)
                self.throwable_entity(item)
        self.space_suit(name)
        self.ship()

    def throwable_entity(self, item):
        """The projectile entity a throwable item launches, drawn like a snowball with the item's icon."""
        hit = {"stick_in_ground": {"shake_time": 0}}
        projectile = {"power": 1.3, "gravity": 0.05, "inertia": 0.99, "liquid_inertia": 0.6, "anchor": 1, "offset": [0, -0.1, 0],
                      "on_hit": hit}
        components = {"minecraft:collision_box": {"width": 0.25, "height": 0.25}, "minecraft:physics": {},
                      "minecraft:pushable": {"is_pushable": False, "is_pushable_by_piston": True}, "minecraft:projectile": projectile}
        groups, events = {}, {}
        if item.startswith("steel_ball_"):
            projectile["should_bounce"] = True
            hit["impact_damage"] = {"damage": 2, "knockback": True, "destroy_on_hit": False}
        elif item == "blast_charge":
            hit["definition_event"] = {"affect_projectile": True, "event_trigger": {"event": "cosmos:arm", "target": "self"}}
            components["minecraft:health"] = {"value": 1, "max": 1}
            components["minecraft:damage_sensor"] = {"triggers": [
                {"cause": cause, "deals_damage": "no", "on_damage": {"event": "cosmos:chain", "target": "self"}}
                for cause in ("entity_explosion", "block_explosion")] + [{"cause": "all", "deals_damage": "no"}]}
            explode = {"power": 4.25, "causes_fire": False, "breaks_blocks": True, "fuse_lit": True, "destroy_affected_by_griefing": True}
            groups = {"cosmos:armed": {"minecraft:explode": dict(explode, fuse_length=3.0)},
                      "cosmos:chained": {"minecraft:explode": dict(explode, fuse_length=0.2)}}
            events = {"cosmos:arm": {"add": {"component_groups": ["cosmos:armed"]}},
                      "cosmos:chain": {"remove": {"component_groups": ["cosmos:armed"]}, "add": {"component_groups": ["cosmos:chained"]}}}
        entity = {"description": {"identifier": "cosmos:" + item, "is_spawnable": False, "is_summonable": True},
                  "components": components}
        if groups:
            entity["component_groups"] = groups
            entity["events"] = events
        write_json(os.path.join(BP, "entities", item + ".json"), {"format_version": "1.21.0", "minecraft:entity": entity})
        write_json(os.path.join(RP, "entity", item + ".entity.json"), {"format_version": "1.10.0", "minecraft:client_entity": {"description": {
            "identifier": "cosmos:" + item, "materials": {"default": "snowball"}, "textures": {"default": "textures/items/cosmos/" + item},
            "geometry": {"default": "geometry.item_sprite"}, "render_controllers": ["controller.render.item_sprites"],
            "animations": {"flying": "animation.actor.billboard"}, "scripts": {"animate": ["flying"]}}}})

    def space_suit(self, name):
        """SpaceSuitItem: iron-level armour (durability 11/16/15/13 x 15, defence 2/6/5/2, enchantability
        9) drawn with SpaceSuitModel on textures/entity/steel_spacesuit.png."""
        texture = os.path.join(self.source.assets, "textures", "entity", "steel_spacesuit.png")
        os.makedirs(os.path.join(RP, "textures", "models", "armor", "cosmos"), exist_ok=True)
        shutil.copyfile(texture, os.path.join(RP, "textures", "models", "armor", "cosmos", "steel_spacesuit.png"))

        def cube(x, y, z, w, h, d, offset, u, v, inflate, mirror):
            # Java model space (y down from the neck) to Bedrock (y up from the feet), as for the player model.
            ox, oy, oz = offset
            out = {"origin": [ox + x, 24 - (oy + y + h), oz + z], "size": [w, h, d], "uv": [u, v], "inflate": inflate}
            if mirror:
                out["mirror"] = True
            return out

        parts = {  # SpaceSuitModel.createBodyLayer: player bone, part offset, boxes (x y z w h d u v inflate mirror)
            "helmet": [("head", (0, 0, 0), [(-4, -8, -4, 8, 8, 8, 0, 0, 0.75, False)])],
            "chestplate": [("body", (0, 0, 0), [(-4, 0, -2, 8, 12, 4, 16, 16, 0.5, False), (-5.5, -2, 3.25, 11, 15, 4, 0, 32, 0.75, False)]),
                           ("leftArm", (5, 2, 0), [(-1, -2, -2, 4, 12, 4, 40, 16, 0.75, True)]),
                           ("rightArm", (-5, 2, 0), [(-3, -2, -2, 4, 12, 4, 40, 16, 0.75, False)])],
            "leggings": [("leftLeg", (1.9, 12, 0), [(-2, 0, -2, 4, 6, 4, 0, 17, 0.5, True)]),
                         ("rightLeg", (-1.9, 12, 0), [(-2.2, 0, -2, 4, 6, 4, 0, 17, 0.5, False)])],
            "boots": [("leftLeg", (1.9, 12, 0), [(-2, 7, -2, 4, 5, 4, 30, 42, 0.5, True)]),
                      ("rightLeg", (-1.9, 12, 0), [(-2.2, 7, -2, 4, 5, 4, 30, 42, 0.5, False)])],
        }
        stats = {"helmet": ("slot.armor.head", "armor_head", 2, 11), "chestplate": ("slot.armor.chest", "armor_torso", 6, 16),
                 "leggings": ("slot.armor.legs", "armor_legs", 5, 15), "boots": ("slot.armor.feet", "armor_feet", 2, 13)}
        layers = {"helmet": "helmet", "chestplate": "chest", "leggings": "leg", "boots": "boot"}
        pivots = {"head": [0, 24, 0], "body": [0, 24, 0], "leftArm": [5, 22, 0], "rightArm": [-5, 22, 0], "leftLeg": [1.9, 12, 0], "rightLeg": [-1.9, 12, 0]}
        for piece, bones in parts.items():
            item = "space_suit_" + piece
            slot, enchant, protection, durability = stats[piece]
            components = {"minecraft:max_stack_size": 1, "minecraft:wearable": {"slot": slot, "protection": protection},
                          "minecraft:durability": {"max_durability": durability * 15},
                          "minecraft:enchantable": {"slot": enchant, "value": 9},
                          "minecraft:tags": {"tags": ["minecraft:is_armor"]}}
            if not self.item(item, components, category="equipment"):
                continue
            self.lang["item.cosmos.%s.name" % item] = name("item.cosmos." + item)
            geometry = "geometry.cosmos." + item
            out = [{"name": bone, "pivot": pivots[bone], "cubes": [cube(*box[:6], offset, *box[6:]) for box in boxes]} for bone, offset, boxes in bones]
            write_json(os.path.join(RP, "models", "entity", "cosmos", item + ".geo.json"), {"format_version": "1.16.0", "minecraft:geometry": [{
                "description": {"identifier": geometry, "texture_width": 64, "texture_height": 64}, "bones": out}]})
            write_json(os.path.join(RP, "attachables", "cosmos", item + ".json"), {"format_version": "1.10.0", "minecraft:attachable": {
                "description": {"identifier": "cosmos:" + item,
                                "materials": {"default": "armor", "enchanted": "armor_enchanted"},
                                "textures": {"default": "textures/models/armor/cosmos/steel_spacesuit", "enchanted": "textures/misc/enchanted_item_glint"},
                                "geometry": {"default": geometry},
                                "scripts": {"parent_setup": "variable.%s_layer_visible = 0.0;" % layers[piece]},
                                "render_controllers": ["controller.render.armor"]}}})

    def ship(self):
        """The Steel Ship (SteelShip, Spaceship): the item places an entity without a picture of its
        own, which carries the pilot; native code flies and draws it."""
        model = self.source.json("assets", "cosmos", "models", "item", "steel_ship.json")
        texture = os.path.join(self.source.assets, "textures", "item", "ship_steel.png")
        if not model or not os.path.exists(texture):
            self.skipped.append("steel ship (no model)")
            return
        size = model.get("texture_size", [16, 16])
        # No cubes: SpaceScene draws the ship itself, turned and animated (ship_model).
        write_json(os.path.join(RP, "models", "entity", "cosmos", "steel_ship.geo.json"), {
            "format_version": "1.16.0", "minecraft:geometry": [{
                "description": {"identifier": "geometry.cosmos.steel_ship", "texture_width": size[0], "texture_height": size[1],
                                "visible_bounds_width": 5, "visible_bounds_height": 4, "visible_bounds_offset": [0, 1.25, 0]},
                "bones": [{"name": "ship", "pivot": [0, 0, 0]}]}]})
        os.makedirs(os.path.join(RP, "textures", "entity", "cosmos"), exist_ok=True)
        shutil.copyfile(texture, os.path.join(RP, "textures", "entity", "cosmos", "steel_ship.png"))
        self.ship_icon(model, texture, os.path.join(RP, "textures", "items", "cosmos", "steel_ship.png"))
        self.item_textures["texture_data"]["cosmos_steel_ship"] = {"textures": "textures/items/cosmos/steel_ship"}
        write_json(os.path.join(BP, "items", "steel_ship.json"), {"format_version": FORMAT, "minecraft:item": {
            "description": {"identifier": "cosmos:steel_ship", "menu_category": {"category": "equipment"}},
            "components": {"minecraft:icon": "cosmos_steel_ship", "minecraft:display_name": {"value": "item.cosmos.steel_ship.name"},
                           "minecraft:max_stack_size": 1, "minecraft:entity_placer": {"entity": "cosmos:steel_ship"}}}})
        self.defined.add("cosmos:steel_ship")
        name = self.names.get("item.cosmos.steel_ship", "Steel Ship")
        self.lang["item.cosmos.steel_ship.name"] = name
        self.lang["entity.cosmos:steel_ship.name"] = self.names.get("entity.cosmos.space_ship", name)
        self.lang["action.interact.cosmos.board"] = "Board"
        no = lambda cause: {"cause": cause, "deals_damage": "no"}
        write_json(os.path.join(BP, "entities", "steel_ship.json"), {"format_version": "1.21.0", "minecraft:entity": {
            "description": {"identifier": "cosmos:steel_ship", "is_spawnable": False, "is_summonable": True},
            "components": {
                "minecraft:type_family": {"family": ["cosmos_ship", "inanimate"]},
                "minecraft:collision_box": {"width": 2.6, "height": 1.8},
                "minecraft:health": {"value": 40, "max": 40},
                "minecraft:physics": {"has_gravity": False, "has_collision": False},
                "minecraft:pushable": {"is_pushable": False, "is_pushable_by_piston": False},
                "minecraft:knockback_resistance": {"value": 1.0},
                "minecraft:fire_immune": {},
                "minecraft:breathable": {"breathes_air": True, "breathes_water": True, "breathes_lava": True, "breathes_solids": True},
                "minecraft:damage_sensor": {"triggers": [no(c) for c in ("fall", "fly_into_wall", "suffocation", "drowning", "fire",
                                                                           "fire_tick", "freezing", "magma", "contact")]},
                "minecraft:rideable": {"seat_count": 1, "family_types": ["player"], "interact_text": "action.interact.cosmos.board",
                                       "pull_in_entities": False, "seats": [{"position": [0.0, 0.38, -0.2]}]},
                "minecraft:body_rotation_always_follows_head": {},
                "minecraft:loot": {"table": "loot_tables/entities/cosmos/steel_ship.json"}}}})
        write_json(os.path.join(BP, "loot_tables", "entities", "cosmos", "steel_ship.json"), {"pools": [{
            "rolls": 1, "entries": [{"type": "item", "name": "cosmos:steel_ship", "weight": 1}]}]})
        write_json(os.path.join(RP, "entity", "steel_ship.entity.json"), {"format_version": "1.10.0", "minecraft:client_entity": {"description": {
            "identifier": "cosmos:steel_ship", "materials": {"default": "entity_alphatest"},
            "textures": {"default": "textures/entity/cosmos/steel_ship"}, "geometry": {"default": "geometry.cosmos.steel_ship"},
            "render_controllers": ["controller.render.default"]}}})

    @staticmethod
    def ship_icon(model, texture, out):
        """A 32x32 inventory icon of the ship model as the Java GUI shows it (rotation 30, 135):
        each face filled with its texture's mean colour and shaded by its direction."""
        from PIL import Image, ImageDraw
        import math
        atlas = Image.open(texture).convert("RGBA")
        tw, th = model.get("texture_size", [16, 16])

        def mean(uv):
            u0, v0, u1, v1 = uv[0] * tw / 16.0, uv[1] * th / 16.0, uv[2] * tw / 16.0, uv[3] * th / 16.0
            box = (int(min(u0, u1)), int(min(v0, v1)), max(int(min(u0, u1)) + 1, int(math.ceil(max(u0, u1)))),
                   max(int(min(v0, v1)) + 1, int(math.ceil(max(v0, v1)))))
            pixels = [p for p in atlas.crop(box).get_flattened_data() if p[3] > 0]
            if not pixels:
                return None
            return tuple(sum(p[i] for p in pixels) // len(pixels) for i in range(3))

        def rotate(p, axis, degrees, origin):
            a = math.radians(degrees)
            x, y, z = (p[0] - origin[0], p[1] - origin[1], p[2] - origin[2])
            c, s = math.cos(a), math.sin(a)
            if axis == "x":
                y, z = y * c - z * s, y * s + z * c
            elif axis == "y":
                x, z = x * c + z * s, -x * s + z * c
            else:
                x, y = x * c - y * s, x * s + y * c
            return (x + origin[0], y + origin[1], z + origin[2])

        def view(p):
            p = rotate(p, "y", 135, (8, 8, 8))
            return rotate(p, "x", 30, (8, 8, 8))

        corners = {"north": [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)], "south": [(0, 0, 1), (1, 0, 1), (1, 1, 1), (0, 1, 1)],
                   "west": [(0, 0, 0), (0, 0, 1), (0, 1, 1), (0, 1, 0)], "east": [(1, 0, 0), (1, 0, 1), (1, 1, 1), (1, 1, 0)],
                   "down": [(0, 0, 0), (1, 0, 0), (1, 0, 1), (0, 0, 1)], "up": [(0, 1, 0), (1, 1, 0), (1, 1, 1), (0, 1, 1)]}
        light = {"up": 1.0, "down": 0.5, "north": 0.8, "south": 0.8, "west": 0.65, "east": 0.65}
        polygons = []
        for element in model["elements"]:
            lo, hi = element["from"], element["to"]
            rotation = element.get("rotation") or {}
            for face, data in element.get("faces", {}).items():
                colour = data.get("uv") and mean(data["uv"])
                if not colour:
                    continue
                points = []
                for corner in corners[face]:
                    p = tuple(lo[i] + (hi[i] - lo[i]) * corner[i] for i in range(3))
                    if rotation.get("angle"):
                        p = rotate(p, rotation["axis"], rotation["angle"], rotation["origin"])
                    points.append(view(p))
                depth = sum(p[2] for p in points) / 4
                polygons.append((depth, [(p[0], p[1]) for p in points], tuple(min(255, int(c * light[face] * 1.35)) for c in colour)))
        xs = [x for _, pts, _ in polygons for x, _ in pts]
        ys = [y for _, pts, _ in polygons for _, y in pts]
        span = max(max(xs) - min(xs), max(ys) - min(ys))
        big = 256
        fit = (big - 16) / span
        cx, cy = (max(xs) + min(xs)) / 2, (max(ys) + min(ys)) / 2
        image = Image.new("RGBA", (big, big), (0, 0, 0, 0))
        draw = ImageDraw.Draw(image)
        # Far faces first: after the view turn the camera looks down -z, so larger z is nearer.
        for _, points, colour in sorted(polygons, key=lambda entry: entry[0]):
            draw.polygon([(big / 2 + (x - cx) * fit, big / 2 - (y - cy) * fit) for x, y in points], fill=colour + (255,))
        image.resize((32, 32), Image.LANCZOS).save(out)

    def write_recipes(self):
        """Cosmic Horizons' crafting, smelting, blasting and stonecutting recipes as Bedrock recipes."""
        folder = os.path.join(self.source.generated, "data", "cosmos", "recipes")
        written = 0
        for file in sorted(os.listdir(folder)):
            recipe = json.loads(read(os.path.join(folder, file)))
            kind, identifier = recipe["type"], "cosmos:" + file[:-5]
            description = {"identifier": identifier}
            if kind in ("minecraft:smelting", "minecraft:blasting"):
                source, result = recipe["ingredient"]["item"], recipe["result"]
                items = [source, result]
                body = {"minecraft:recipe_furnace": {"description": description, "tags": ["furnace" if kind.endswith("smelting") else "blast_furnace"],
                                                     "input": source, "output": result}}
            elif kind == "minecraft:stonecutting":
                source, result = recipe["ingredient"]["item"], recipe["result"]
                items = [source, result]
                body = {"minecraft:recipe_shapeless": {"description": description, "tags": ["stonecutter"], "priority": 0,
                                                       "ingredients": [{"item": source}], "result": {"item": result, "count": recipe.get("count", 1)}}}
            elif kind == "minecraft:crafting_shaped":
                key = {k: {"item": v["item"]} for k, v in recipe["key"].items()}
                result = recipe["result"]
                items = [v["item"] for v in key.values()] + [result["item"]]
                body = {"minecraft:recipe_shaped": {"description": description, "tags": ["crafting_table"], "pattern": recipe["pattern"], "key": key,
                                                    "result": {"item": result["item"], "count": result.get("count", 1)}}}
            elif kind == "minecraft:crafting_shapeless":
                result = recipe["result"]
                items = [i["item"] for i in recipe["ingredients"]] + [result["item"]]
                body = {"minecraft:recipe_shapeless": {"description": description, "tags": ["crafting_table"],
                                                       "ingredients": [{"item": i["item"]} for i in recipe["ingredients"]],
                                                       "result": {"item": result["item"], "count": result.get("count", 1)}}}
            else:
                self.skipped.append("recipe %s (%s)" % (file[:-5], kind))
                continue
            missing = [i for i in items if i.startswith("cosmos:") and i not in self.defined]
            if missing:
                self.skipped.append("recipe %s (needs %s)" % (file[:-5], ", ".join(missing)))
                continue
            write_json(os.path.join(BP, "recipes", file), dict({"format_version": "1.20.10"}, **body))
            written += 1
        return written


def read_nbt(data):
    """A Java NBT document (uncompressed bytes) as Python values."""
    pos = 0

    def take(n):
        nonlocal pos
        chunk = data[pos:pos + n]
        pos += n
        return chunk

    def string():
        (n,) = struct.unpack(">H", take(2))
        return take(n).decode("utf-8")

    def payload(tag):
        if tag in (1, 2, 3, 4, 5, 6):
            fmt = {1: ">b", 2: ">h", 3: ">i", 4: ">q", 5: ">f", 6: ">d"}[tag]
            return struct.unpack(fmt, take(struct.calcsize(fmt)))[0]
        if tag == 7:
            (n,) = struct.unpack(">i", take(4))
            return take(n)
        if tag == 8:
            return string()
        if tag == 9:
            inner = take(1)[0]
            (n,) = struct.unpack(">i", take(4))
            return [payload(inner) for _ in range(n)]
        if tag == 10:
            out = {}
            while True:
                inner = take(1)[0]
                if inner == 0:
                    return out
                key = string()
                out[key] = payload(inner)
        if tag in (11, 12):
            (n,) = struct.unpack(">i", take(4))
            size = 4 if tag == 11 else 8
            return list(struct.unpack(">%d%s" % (n, "i" if tag == 11 else "q"), take(size * n)))
        raise ValueError("NBT tag %d" % tag)

    tag = take(1)[0]
    string()
    return payload(tag)


def meteor_structures(source):
    """The meteorites a crash buries (data/cosmos/structures/*_meteor_*.nbt) as JSON for the mod:
    size, palette of Java block states and the blocks as [x, y, z, palette index]."""
    folder = os.path.join(source.main, "resources", "data", "cosmos", "structures")
    out = os.path.join(ROOT, "assets", "cosmos", "structures")
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    count = 0
    for file in sorted(os.listdir(folder)):
        if not file.endswith(".nbt") or "_meteor_" not in file:
            continue
        with gzip.open(os.path.join(folder, file)) as f:
            nbt = read_nbt(f.read())
        palette = []
        for entry in nbt.get("palette") or nbt["palettes"][0]:
            props = entry.get("Properties", {})
            state = entry["Name"]
            if props:
                state += "[" + ",".join("%s=%s" % (k, props[k]) for k in sorted(props)) + "]"
            palette.append(state)
        blocks = [list(block["pos"]) + [block["state"]] for block in nbt["blocks"]]
        write_json(os.path.join(out, file[:-4] + ".json"), {"size": nbt["size"], "palette": palette, "blocks": blocks})
        count += 1
    return count


def meteor_models(source):
    """The falling meteors' rocks (models/universe/*_meteor_*.obj) as triangle lists for the mod:
    per model, [x, y, z, u, v, nx, ny, nz] corners, three a triangle, v flipped to image rows; and
    their texture, textures/universe/misc/meteor_atlas.png, copied unmodified."""
    folder = os.path.join(source.assets, "models", "universe")
    models = {}
    for file in sorted(os.listdir(folder)):
        if not file.endswith(".obj") or "_meteor_" not in file:
            continue
        positions, uvs, normals, corners = [], [], [], []
        for line in read(os.path.join(folder, file)).splitlines():
            parts = line.split()
            if not parts:
                continue
            if parts[0] == "v":
                positions.append([float(p) for p in parts[1:4]])
            elif parts[0] == "vt":
                uvs.append([float(parts[1]), 1 - float(parts[2])])
            elif parts[0] == "vn":
                normals.append([float(p) for p in parts[1:4]])
            elif parts[0] == "f":
                face = []
                for corner in parts[1:]:
                    p, t, n = (corner.split("/") + ["", ""])[:3]
                    face.append(positions[int(p) - 1] + (uvs[int(t) - 1] if t else [0, 0]) + (normals[int(n) - 1] if n else [0, 1, 0]))
                for i in range(1, len(face) - 1):
                    corners += [face[0], face[i], face[i + 1]]
        models[file[:-4]] = [[round(value, 6) for value in corner] for corner in corners]
    path = os.path.join(ROOT, "assets", "cosmos", "meteors.json")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(models, f, separators=(",", ":"))
        f.write("\n")
    atlas = os.path.join(ROOT, "assets", "cosmos", "textures", "universe", "misc", "meteor_atlas.png")
    os.makedirs(os.path.dirname(atlas), exist_ok=True)
    shutil.copyfile(os.path.join(source.assets, "textures", "universe", "misc", "meteor_atlas.png"), atlas)
    return len(models)


def storm_models(source):
    """The tornado and twister models and the noise texture that shapes them, copied unmodified."""
    models = os.path.join(ROOT, "assets", "cosmos", "models")
    os.makedirs(models, exist_ok=True)
    for name in ("tornado", "twister"):
        shutil.copyfile(os.path.join(source.assets, "models", "universe", "weather", name + ".obj"), os.path.join(models, name + ".obj"))
    shutil.copyfile(os.path.join(source.assets, "textures", "universe", "misc", "noise.png"),
                    os.path.join(ROOT, "assets", "cosmos", "textures", "universe", "misc", "noise.png"))


def ship_model(source):
    """The Steel Ship's model (models/ship/t1.glb) for the mod, as cosmos/ship.json, and its textures.
    Every piece that can move on its own becomes a part with its corners at rest ([x, y, z, u, v, nx,
    ny, nz], three a triangle). An animation holds, for each part it moves, one 3x4 matrix a frame
    (by columns) that takes the rest pose to that frame's."""
    import struct
    import numpy as np
    data = open(os.path.join(source.assets, "models", "ship", "t1.glb"), "rb").read()
    length = struct.unpack("<I", data[12:16])[0]
    gltf, binary = json.loads(data[20:20 + length]), data[28 + length:]
    kinds = {5120: "i1", 5121: "u1", 5122: "<i2", 5123: "<u2", 5125: "<u4", 5126: "<f4"}
    widths = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}

    def accessor(index):
        a = gltf["accessors"][index]
        view = gltf["bufferViews"][a["bufferView"]]
        kind, width = np.dtype(kinds[a["componentType"]]), widths[a["type"]]
        start, stride = view.get("byteOffset", 0) + a.get("byteOffset", 0), view.get("byteStride", kind.itemsize * width)
        rows = [np.frombuffer(binary, kind, width, start + i * stride) for i in range(a["count"])]
        return np.array(rows, dtype=np.float64)

    def matrix(t, r, s):
        x, y, z, w = r
        m = np.eye(4)
        m[:3, :3] = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                              [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                              [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]]) * np.array(s)
        m[:3, 3] = t
        return m

    nodes = gltf["nodes"]
    parent = {child: i for i, node in enumerate(nodes) for child in node.get("children", [])}
    rest = [(n.get("translation", [0, 0, 0]), n.get("rotation", [0, 0, 0, 1]), n.get("scale", [1, 1, 1])) for n in nodes]

    def poses(local):
        done = {}

        def world(i):
            if i not in done:
                done[i] = matrix(*local[i]) if i not in parent else world(parent[i]) @ matrix(*local[i])
            return done[i]
        return [world(i) for i in range(len(nodes))]

    at_rest = poses(rest)
    parts = {}
    for i, node in enumerate(nodes):
        if "mesh" not in node:
            continue
        for primitive in gltf["meshes"][node["mesh"]]["primitives"]:
            a = primitive["attributes"]
            position, normal, uv = accessor(a["POSITION"]), accessor(a["NORMAL"]), accessor(a["TEXCOORD_0"])
            bone = np.full(len(position), i)
            if "skin" in node:
                skin = gltf["skins"][node["skin"]]
                joints, weights, bind = accessor(a["JOINTS_0"]).astype(int), accessor(a["WEIGHTS_0"]), accessor(skin["inverseBindMatrices"])
                assert (weights.max(axis=1) > 0.99).all(), "the ship's hull bends"
                which = joints[np.arange(len(joints)), weights.argmax(axis=1)]
                bone = np.array(skin["joints"])[which]
                place = [at_rest[skin["joints"][j]] @ bind[j].reshape(4, 4).T for j in which]
            else:
                place = [at_rest[i]] * len(position)
            position = np.array([(m @ [*p, 1])[:3] for m, p in zip(place, position)])
            normal = np.array([m[:3, :3] @ n for m, n in zip(place, normal)])
            normal /= np.linalg.norm(normal, axis=1)[:, None]
            for corner in accessor(primitive["indices"])[:, 0].astype(int):
                parts.setdefault(int(bone[corner]), []).append([round(float(v), 5) + 0.0 for v in (*position[corner], *uv[corner], *normal[corner])])
    order = sorted(parts)
    animations = []
    for animation in gltf["animations"]:
        tracks, duration = [], 0
        for channel in animation["channels"]:
            sampler = animation["samplers"][channel["sampler"]]
            times, values = accessor(sampler["input"])[:, 0], accessor(sampler["output"])
            duration = max(duration, float(times[-1]))
            tracks.append((channel["target"]["node"], {"translation": 0, "rotation": 1, "scale": 2}[channel["target"]["path"]], times, values))
        frames = int(round(duration * 24)) + 1
        moved = {part: [] for part in order}
        for frame in range(frames):
            now, local = duration * frame / (frames - 1), [list(r) for r in rest]
            for node, slot, times, values in tracks:
                k = int(np.clip(np.searchsorted(times, now, "right") - 1, 0, len(times) - 2))
                t = float(np.clip((now - times[k]) / (times[k + 1] - times[k]), 0, 1))
                a, b = values[k], values[k + 1]
                if slot == 1 and np.dot(a, b) < 0:
                    b = -b
                value = a + (b - a) * t
                local[node][slot] = value / np.linalg.norm(value) if slot == 1 else value
            world = poses(local)
            for part in order:
                moved[part].append((world[part] @ np.linalg.inv(at_rest[part]))[:3].T.flatten())
        still = np.eye(4)[:3].T.flatten()
        animations.append({"name": animation["name"], "duration": round(duration, 5), "frames": frames,
                           "parts": {str(order.index(part)): [round(float(v), 5) + 0.0 for m in moved[part] for v in m]
                                     for part in order if np.abs(np.array(moved[part]) - still).max() > 1e-4}})
    out = os.path.join(ROOT, "assets", "cosmos")
    with open(os.path.join(out, "ship.json"), "w", encoding="utf-8", newline="\n") as file:
        json.dump({"parts": [{"name": nodes[part]["name"], "corners": parts[part]} for part in order], "animations": animations}, file,
                  separators=(",", ":"))
    os.makedirs(os.path.join(out, "textures", "ship"), exist_ok=True)
    for name in ("albedo", "emissive"):
        shutil.copyfile(os.path.join(source.assets, "textures", "ship", "steel", name + ".png"), os.path.join(out, "textures", "ship", name + ".png"))


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    source = Source(sys.argv[1])
    version = [int(part) for part in (sys.argv[2] if len(sys.argv) > 2 else "0.7.0").split(".")]
    # Blocks the Moon and Mars terrain uses go in the "nature" creative tab.
    terrain = {"cosmos:basalt_spike"}
    for folder, _, files in os.walk(os.path.join(ROOT, "assets", "cosmos", "worldgen")):
        for file in files:
            if file.endswith(".json"):
                terrain |= set(re.findall(r'"Name"\s*:\s*"(cosmos:\w+)"', read(os.path.join(folder, file))))
    for folder in (BP, RP):
        shutil.rmtree(folder, ignore_errors=True)
    os.makedirs(os.path.join(RP, "textures", "blocks", "cosmos"))
    os.makedirs(os.path.join(RP, "textures", "items", "cosmos"))
    packs = Packs(source, terrain)

    states_dir = os.path.join(source.generated, "assets", "cosmos", "blockstates")
    blocks = set()
    main_states = os.path.join(source.assets, "blockstates")
    files = {file: os.path.join(states_dir, file) for file in os.listdir(states_dir)}
    for file in os.listdir(main_states):
        files.setdefault(file, os.path.join(main_states, file))
    for file in sorted(files):
        identifier = packs.block(file[:-5], json.loads(read(files[file])))
        if identifier:
            blocks.add(identifier)
    packs.write_items(blocks)
    recipes = packs.write_recipes()

    for key, png in packs.textures.items():
        if png:  # Generated ones are written in place.
            shutil.copyfile(png, os.path.join(RP, "textures", "blocks", "cosmos", key[len("cosmos_"):] + ".png"))
    write_json(os.path.join(RP, "textures", "terrain_texture.json"), {
        "resource_pack_name": "cosmos", "texture_name": "atlas.terrain", "padding": 8, "num_mip_levels": 4,
        "texture_data": {key: {"textures": "textures/blocks/cosmos/" + key[len("cosmos_"):]} for key in sorted(packs.textures)}})
    write_json(os.path.join(RP, "blocks.json"), packs.blocks_json)
    write_json(os.path.join(RP, "models", "blocks", "cross.geo.json"), {
        "format_version": "1.21.0",
        "minecraft:geometry": [{
            "description": {"identifier": "geometry.cosmos.cross", "texture_width": 16, "texture_height": 16},
            # Two planes along the diagonals, as Java's block/cross (14.4 wide, rescaled by 1/cos 45).
            "bones": [{"name": "cross", "pivot": [0, 0, 0], "cubes": [
                {"origin": [-10.18, 0, 0], "size": [20.36, 16, 0], "pivot": [0, 0, 0], "rotation": [0, angle, 0],
                 "uv": {"north": {"uv": [0, 0], "uv_size": [16, 16]}, "south": {"uv": [16, 0], "uv_size": [-16, 16]}}}
                for angle in (45, -45)]}],
        }],
    })
    os.makedirs(os.path.join(RP, "texts"), exist_ok=True)
    with open(os.path.join(RP, "texts", "en_US.lang"), "w", encoding="utf-8", newline="\n") as f:
        for key in sorted(packs.lang):
            f.write("%s=%s\n" % (key, packs.lang[key]))
    write_json(os.path.join(RP, "texts", "languages.json"), ["en_US"])
    header = {"min_engine_version": [1, 21, 70], "version": version}
    write_json(os.path.join(BP, "manifest.json"), {"format_version": 2, "header": dict(
        name="Cosmic Horizons Bedrock", description="Cosmic Horizons blocks and items (CC BY-NC-SA 4.0, (c) GHO__ST)", uuid=BP_UUID, **header),
        "modules": [{"type": "data", "uuid": BP_MODULE, "version": version}],
        "dependencies": [{"uuid": RP_UUID, "version": version}]})
    write_json(os.path.join(RP, "manifest.json"), {"format_version": 2, "header": dict(
        name="Cosmic Horizons Bedrock", description="Cosmic Horizons textures (CC BY-NC-SA 4.0, (c) GHO__ST)", uuid=RP_UUID, **header),
        "modules": [{"type": "resources", "uuid": RP_MODULE, "version": version}]})
    icon = os.path.join(source.main, "resources", "logo.png")
    for folder in (BP, RP):
        if os.path.exists(icon):
            shutil.copyfile(icon, os.path.join(folder, "pack_icon.png"))

    # CosmosGravityBlock: blocks that fall like sand. Bedrock packs cannot say so; the mod reads this list.
    falling = sorted("cosmos:" + name for name, props in packs.props.items() if props["falls"] and "cosmos:" + name in blocks)
    write_json(os.path.join(ROOT, "assets", "cosmos", "falling_blocks.json"), falling)

    structures = meteor_structures(source)
    print("%d meteorite structures, %d meteor models" % (structures, meteor_models(source)))
    storm_models(source)
    ship_model(source)

    guesses = sorted(name for name, props in packs.props.items() if props["guess"] and "cosmos:" + name in blocks)
    print("%d blocks (%d falling), %d items, %d recipes, %d textures" % (len(blocks), len(falling), len(packs.defined - blocks), recipes, len(packs.textures)))
    print("left out:", ", ".join(packs.skipped) or "none")
    print("default properties (stone) for:", ", ".join(guesses) or "none")
    missing = sorted(terrain - blocks - {name for name in terrain if name.startswith("minecraft:")})
    print("terrain blocks missing:", ", ".join(missing) or "none")


if __name__ == "__main__":
    main()
