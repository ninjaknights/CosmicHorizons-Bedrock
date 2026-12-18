-- Use LeviMC's release binary and the dependency graph of its matching client recipe.
package("levilamina-client-sdk")
    set_base("levilamina")
    add_configs("target_type", {default = "client", values = {"client"}, type = "string", description = "Bedrock client SDK"})
    add_versions("26.60.14", "9a5a19c926acf78118e0bb93c5e02276d64f114b")
    add_resources("26.60.14", "client",
        "https://github.com/LiteLDev/LeviLamina/releases/download/v26.60.14/levilamina-v26.60.14-client-release-windows-x64.zip",
        "b16b5e1ec296d6872ace155a005506396ea254f88a2462a1f8e539f6eed8339f")
    add_links("LeviLamina")

    on_install("windows|x64", function(package)
        import("lib.detect.find_tool")
        local readobj = assert(find_tool("llvm-readobj"), "Add the LLVM bin directory to PATH")
        local dlltool = assert(find_tool("llvm-dlltool"), "llvm-dlltool is required to create the import library")
        local dll = path.join(package:resourcedir("client"), "LeviLamina", "LeviLamina.dll")
        local exports = os.iorunv(readobj.program, {"--coff-exports", dll})
        local definition = {"LIBRARY LeviLamina.dll", "EXPORTS"}
        for name in exports:gmatch("\n%s*Name: ([^\r\n]+)") do
            table.insert(definition, name)
        end
        assert(#definition > 2, "No exports found in the LeviLamina client release")
        local def = os.tmpfile() .. ".def"
        io.writefile(def, table.concat(definition, "\n") .. "\n")
        local library = path.join(package:installdir("lib"), "LeviLamina.lib")
        os.vrunv(dlltool.program, {"-m", "i386:x86-64", "-d", def, "-l", library})
        os.rm(def)

        for _, side in ipairs({"common", "client"}) do
            local rc = os.execv("robocopy", {path.join("src", side, "common"), package:installdir("include"),
                "*.h", "*.hpp", "*.inl", "/S", "/MT:8", "/R:1", "/W:1", "/NFL", "/NDL", "/NJH", "/NJS", "/NP"},
                {try = true})
            assert(rc >= 0 and rc < 8, "Failed to install " .. side .. " headers")
        end
    end)
package_end()
