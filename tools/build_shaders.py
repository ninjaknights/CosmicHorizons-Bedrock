"""Compiles shaders/space.hlsl into assets/cosmos/shaders/space.bin.

    python tools/build_shaders.py <game folder>/data/renderer/materials

Needs the Windows SDK (dxc.exe and fxc.exe). The game's material files are only read: each output
shader is stored with the size and hash of the game shader it stands in for, and nothing of the
game's is copied. Run it again when the shader changes or the game updates its materials.

File format, little endian: "CHSH", u32 version, u32 count, then per shader
u64 hash (FNV-1a) and u32 size of the game's shader, u32 size and bytes of ours.
"""
import glob
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "shaders" / "space.hlsl"
OUTPUT = ROOT / "assets" / "cosmos" / "shaders" / "space.bin"
# Pass and variant flags, as stored in the material: translucent, textured, no alpha test, no tint mask.
KINDS = {
    "Particle": [(None, ["PARTICLE=1"])],
    "MeshFallbackPosUVNormalColor": [("Off", ["PARTICLE=0", "LIT=0"]), ("On", ["PARTICLE=0", "LIT=1"])],
}
PROFILES = {"Direct3D_SM40": "ps_4_0", "Direct3D_SM50": "ps_5_0", "Direct3D_SM60": "ps_6_3", "Direct3D_SM65": "ps_6_5"}


def fnv(data):
    value = 0xCBF29CE484222325
    for byte in data:
        value = (value ^ byte) * 0x100000001B3 & 0xFFFFFFFFFFFFFFFF
    return value


def sdk_tool(name):
    found = sorted(glob.glob(rf"C:\Program Files (x86)\Windows Kits\10\bin\10.*\x64\{name}"))
    if not found:
        sys.exit(f"{name} not found; install the Windows SDK")
    return found[-1]


def compile_shader(profile, defines):
    with tempfile.TemporaryDirectory() as folder:
        out = Path(folder) / "shader.bin"
        modern = profile.startswith("ps_6")
        command = [sdk_tool("dxc.exe" if modern else "fxc.exe"), "/nologo", "/T", profile, "/E", "main", "/O3", "/Fo", str(out)]
        if not modern:
            command.append("/Qstrip_debug")
        for define in defines:
            command += ["/D", define]
        result = subprocess.run(command + [str(SOURCE)], capture_output=True, text=True)
        if result.returncode or not out.exists():
            sys.exit(f"{profile} {defines}:\n{result.stdout}{result.stderr}")
        for line in sorted(set((result.stdout + result.stderr).splitlines())):
            if "warning" in line:
                print(profile, line)
        return out.read_bytes()


def main():
    from lazurite.material import Material  # pip install lazurite

    entries = {}
    compiled = {}
    for name, kinds in KINDS.items():
        material = Material.load_bin_file(str(Path(sys.argv[1]) / f"{name}.material.bin"))
        for shader_pass in material.passes:
            if shader_pass.name not in ("Transparent", "RasterizedTransparent"):
                continue
            for variant in shader_pass.variants:
                flags = dict(variant.flags)
                if flags.get("UseTextures", "On") != "On" or flags.get("AlphaTest", "Off") != "Off" or flags.get("MultiColorTint", "Off") != "Off":
                    continue
                defines = next(d for lit, d in kinds if lit in (None, flags.get("Lit")))
                for shader in variant.shaders:
                    if shader.stage.name != "Fragment":
                        continue
                    profile = PROFILES[shader.platform.name]
                    key = (profile, tuple(defines))
                    if key not in compiled:
                        compiled[key] = compile_shader(profile, defines)
                    original = bytes(shader.bgfx_shader.shader_bytes)
                    entries[fnv(original), len(original)] = compiled[key]
    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    data = b"CHSH" + struct.pack("<II", 1, len(entries))
    for (value, size), code in sorted(entries.items()):
        data += struct.pack("<QII", value, size, len(code)) + code
    OUTPUT.write_bytes(data)
    print(f"{OUTPUT}: {len(entries)} shaders, {len(data)} bytes")


main()
