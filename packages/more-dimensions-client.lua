-- Link against LeviMC's published MoreDimensions client DLL using headers from the matching tag.
package("more-dimensions-client")
    set_homepage("https://github.com/LiteLDev/MoreDimensions")
    set_license("LGPL-3.0")
    add_urls("https://github.com/LiteLDev/MoreDimensions.git")
    add_versions("0.16.0", "7c8cf32ecda43d7513ad84b5529026e8987cfeda")
    add_resources("0.16.0", "client",
        "https://github.com/LiteLDev/MoreDimensions/releases/download/v0.16.0/MoreDimensions-client-windows-x64.zip",
        "014d7f03614c000ef5135d593ba046399be499c8b85c2d690ff060742de0163d")
    add_links("more-dimensions")

    on_install("windows|x64", function(package)
        import("lib.detect.find_tool")
        local readobj = assert(find_tool("llvm-readobj"), "Add the LLVM bin directory to PATH")
        local dlltool = assert(find_tool("llvm-dlltool"), "llvm-dlltool is required to create the import library")
        local dll = path.join(package:resourcedir("client"), "more-dimensions", "more-dimensions.dll")
        local exports = os.iorunv(readobj.program, {"--coff-exports", dll})
        local definition = {"LIBRARY more-dimensions.dll", "EXPORTS"}
        for name in exports:gmatch("\n%s*Name: ([^\r\n]+)") do
            table.insert(definition, name)
        end
        assert(#definition > 2, "No exports found in the MoreDimensions client release")
        local def = os.tmpfile() .. ".def"
        io.writefile(def, table.concat(definition, "\n") .. "\n")
        os.vrunv(dlltool.program, {"-m", "i386:x86-64", "-d", def, "-l", path.join(package:installdir("lib"), "more-dimensions.lib")})
        os.rm(def)
        for _, pattern in ipairs({"src/more_dimensions/api/**.h", "src/more_dimensions/core/Macros.h"}) do
            os.cp(pattern, package:installdir("include"), {rootdir = "src"})
        end
    end)
package_end()
