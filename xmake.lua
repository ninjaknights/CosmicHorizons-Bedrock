set_project("CosmicHorizonsBedrock")
local mod_version = "0.12.2"
set_version(mod_version)
set_languages("c++20")
add_rules("mode.release", "mode.debug")
add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")
includes("packages/levilamina-client-sdk.lua", "packages/more-dimensions-client.lua")

option("target_type")
    set_default("client")
    set_values("client")
option_end()

add_requires("glm 1.0.1")
add_requires("stb 2025.03.14")
add_requires("nlohmann_json 3.12.0")
add_requires("levilamina-client-sdk 26.60.14", {configs = {target_type = "client"}})
add_requires("more-dimensions-client 0.16.0")
add_requires("levibuildscript 0.6.1")
set_runtimes("MD")

target("CosmicHorizonsBedrock")
    set_kind("shared")
    set_toolchains("clang-cl")
    set_exceptions("none")
    add_cxflags("/EHa", "/utf-8", "/W4")
    add_defines("NOMINMAX", "UNICODE", "_HAS_CXX23=1")
    -- Match the EnTT layout used by the pinned LeviLamina release.
    add_defines("ENTT_PACKED_PAGE=128", "ENTT_SPARSE_PAGE=4096", "ENTT_NO_MIXIN")
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker", {modVersion = mod_version, modPlatform = "client"})
    add_packages("levilamina-client-sdk", "more-dimensions-client", "glm", "stb", "nlohmann_json")
    add_includedirs("src")
    add_files("src/**.cpp")
    remove_files("src/rendering/meshes/Sphere.cpp")
    -- The license and the Cosmic Horizons data and textures ship beside the DLL (see assets/cosmos/NOTICE.md).
    after_build(function (target)
        local out = path.join("bin", "CosmicHorizonsBedrock")
        os.tryrm(path.join(out, "cosmos"))
        os.tryrm(path.join(out, "textures"))
        os.cp(path.join(os.projectdir(), "assets", "cosmos"), path.join(out, "cosmos"))
        os.cp(path.join(os.projectdir(), "LICENSE"), path.join(out, "LICENSE.txt"))
        -- Block and item packs (tools/build_packs.py): LeviLamina adds <mod>/behavior_packs and
        -- <mod>/resource_packs to every world.
        for _, kind in ipairs({"behavior_packs", "resource_packs"}) do
            os.tryrm(path.join(out, kind))
            os.cp(path.join(os.projectdir(), "assets", "packs", kind), path.join(out, kind))
        end
    end)

target("sphere-test")
    set_kind("binary")
    set_default(false)
    add_packages("glm")
    add_includedirs("src")
    add_files("tests/sphere.cpp", "src/rendering/meshes/Sphere.cpp")

target("space-test")
    set_kind("binary")
    set_default(false)
    set_toolchains("clang-cl")
    add_cxflags("/EHsc", "/utf-8")
    add_packages("glm", "stb", "nlohmann_json")
    add_includedirs("src")
    add_defines("COSMOS_ASSET_DIR=\"" .. path.join(os.projectdir(), "assets", "cosmos"):gsub("\\", "/") .. "\"")
    add_files("tests/space.cpp", "src/rendering/meshes/SpaceMeshes.cpp", "src/rendering/meshes/RingDust.cpp", "src/rendering/textures/*.cpp",
              "src/rendering/lighting/*.cpp", "src/universe/*.cpp", "src/atmosphere/CubeAtmosphere.cpp", "src/weather/*.cpp")

-- Flies the ship offline and draws it (see the source).
target("ship-test")
    set_kind("binary")
    set_default(false)
    set_toolchains("clang-cl")
    add_cxflags("/EHsc", "/utf-8", "/W4")
    add_packages("glm", "stb", "nlohmann_json")
    add_includedirs("src")
    add_defines("NOMINMAX", "COSMOS_ASSET_DIR=\"" .. path.join(os.projectdir(), "assets", "cosmos"):gsub("\\", "/") .. "\"")
    add_files("tests/ship.cpp", "src/flight/*.cpp")

-- Draws the aurora beside Cosmic Horizons' own shader (see the source).
target("aurora-test")
    set_kind("binary")
    set_default(false)
    set_toolchains("clang-cl")
    add_cxflags("/EHsc", "/utf-8")
    add_packages("glm", "stb", "nlohmann_json")
    add_includedirs("src")
    add_defines("NOMINMAX", "COSMOS_ASSET_DIR=\"" .. path.join(os.projectdir(), "assets", "cosmos"):gsub("\\", "/") .. "\"")
    add_files("tests/aurora.cpp", "src/weather/Aurora.cpp", "src/rendering/textures/ShaderTexture.cpp", "src/universe/*.cpp")

-- Generates Moon and Mars terrain offline and draws it (see the source).
target("worldgen-test")
    set_kind("binary")
    set_default(false)
    set_toolchains("clang-cl")
    add_cxflags("/EHsc", "/utf-8", "/W4")
    add_packages("stb", "nlohmann_json")
    add_includedirs("src")
    add_defines("NOMINMAX", "COSMOS_ASSET_DIR=\"" .. path.join(os.projectdir(), "assets", "cosmos"):gsub("\\", "/") .. "\"")
    add_files("tests/worldgen.cpp", "src/worldgen/*.cpp")

-- Runs our shaders on the graphics card; needs the game's material files (see the source).
target("shader-test")
    set_kind("binary")
    set_default(false)
    set_toolchains("clang-cl")
    add_cxflags("/EHsc", "/utf-8")
    add_packages("glm", "stb", "nlohmann_json")
    add_includedirs("src")
    add_defines("NOMINMAX", "COSMOS_ASSET_DIR=\"" .. path.join(os.projectdir(), "assets", "cosmos"):gsub("\\", "/") .. "\"")
    add_files("tests/shader.cpp", "src/rendering/meshes/SpaceMeshes.cpp", "src/rendering/meshes/RingDust.cpp", "src/rendering/textures/*.cpp", "src/rendering/shaders/*.cpp",
              "src/rendering/lighting/*.cpp", "src/universe/*.cpp", "src/atmosphere/CubeAtmosphere.cpp", "src/weather/*.cpp")
    add_syslinks("d3d12", "dxgi")
