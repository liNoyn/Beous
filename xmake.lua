add_rules("mode.debug", "mode.release")

add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

option("target_type")
    set_default("server")
    set_showmenu(true)
    set_values("server", "client")
option_end()

-- Build against the LeviLamina version your server runs
add_requires("levilamina 26.60.0", {configs = {target_type = get_config("target_type")}})
add_requires("levibuildscript")
add_requires("zstd")

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

target("Beous")
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker", {modVersion = "0.3.0"})
    if is_plat("windows") then
        add_defines("NOMINMAX", "UNICODE", "_HAS_CXX23=1")
        set_exceptions("none") -- do not clash with /EHa
        add_cxflags("/EHa", "/utf-8", "/W4", "/w44265", "/w44289", "/w44296", "/w45263", "/w44738", "/w45204")
        add_cxflags(
            "/EHs",
            "-Wno-microsoft-cast",
            "-Wno-invalid-offsetof",
            "-Wno-c++2b-extensions",
            "-Wno-microsoft-include",
            "-Wno-overloaded-virtual",
            "-Wno-ignored-qualifiers",
            "-Wno-missing-field-initializers",
            "-Wno-potentially-evaluated-expression",
            "-Wno-pragma-system-header-outside-header",
            {tools = {"clang_cl"}}
        )
        set_toolchains("clang-cl")
    end
    add_packages("levilamina", "zstd")
    add_syslinks("bcrypt") -- ES384 for the virtual players' login (Windows CNG)
    set_kind("shared")
    set_languages("c++20")
    set_symbols("debug")
    add_headerfiles("src/**.h")
    add_files("src/**.cpp")
    add_includedirs("src")

-- What can be tested without a server: xmake build beous-tests, then xmake run beous-tests
target("beous-tests")
    set_default(false)
    set_kind("binary")
    set_languages("c++20")
    if is_plat("windows") then
        add_defines("NOMINMAX", "UNICODE")
        add_cxflags("/utf-8", "/W4")
        set_exceptions("cxx")
        set_toolchains("clang-cl")
    end
    add_packages("levilamina", {links = {}, linkdirs = {}}) -- only for nlohmann_json's headers
    add_packages("zstd")
    add_files("tests/*.cpp", "src/commands/Text.cpp", "src/recording/Brec.cpp", "src/recording/Recovery.cpp", "src/recording/Schedule.cpp", "src/storage/*.cpp|SessionStore.cpp")
    add_includedirs("src")
