add_rules("mode.debug", "mode.release")
local befm_version = "0.1.0"
set_version(befm_version)
set_license("LGPL-3.0-only OR GPL-3.0-only")

add_repositories("levimc-repo https://github.com/LiteLDev/xmake-repo.git")

option("target_type")
    set_default("server")
    set_showmenu(true)
    set_values("server", "client")
option_end()

add_requires("levilamina 26.60.13", {configs = {target_type = get_config("target_type")}})
add_requires("levibuildscript")
add_requires("libopus", {configs = {shared = false}})
add_requires("nlohmann_json")

if is_config("target_type", "client") then
    add_requires("miniaudio")
    add_requires("openal-soft 1.24.3", {configs = {shared = true}})
end

if not has_config("vs_runtime") then
    set_runtimes("MD")
end

function apply_common_windows_flags()
    if is_plat("windows") then
        add_defines("NOMINMAX", "UNICODE", "_UNICODE")
        set_exceptions("none")
        add_cxflags("/EHa", "/utf-8", "/W4", "/w44265", "/w44289", "/w44296", "/w45263", "/w44738", "/w45204")
        add_cxflags(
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
    end
end

-- Pure C++20 core static library (zero LeviLamina dependencies, testable on host)
target("svc-core")
    set_kind("static")
    set_languages("c++20")
    apply_common_windows_flags()
    add_packages("libopus", "nlohmann_json")
    add_includedirs("src", "include", {public = true})
    add_files("src/core/**.cpp")
    add_headerfiles("src/core/**.h")
    if is_plat("windows") then
        add_syslinks("bcrypt", "ws2_32")
    end

if is_config("target_type", "client") then
    target("BeFM-Capture")
        set_kind("binary")
        set_languages("c++20")
        add_defines("NOMINMAX", "UNICODE", "_UNICODE")
        add_includedirs("src")
        add_packages("miniaudio", "nlohmann_json")
        add_files("src/capture/main.cpp")
        add_syslinks("ole32", "uuid", "winmm")
end

-- LeviLamina native mod (server or client depending on --target_type)
target("BeFM")
    -- Match LeviLamina's reflected event names (clang omits inline namespaces).
    if is_plat("windows") then
        set_toolchains("clang-cl")
        add_defines("_HAS_CXX23=1")
        add_cxflags("/EHs", {tools = {"clang_cl"}})
    end
    set_kind("shared")
    set_languages("c++20")
    apply_common_windows_flags()
    add_deps("svc-core")
    add_rules("@levibuildscript/linkrule")
    add_rules("@levibuildscript/modpacker", {modVersion = befm_version})
    add_packages("levilamina", "libopus", "nlohmann_json")
    add_includedirs("src", "include", {public = true})
    add_files("src/shared/**.cpp")
    add_headerfiles("src/shared/**.h", "include/**.h")

    if is_plat("windows") then
        add_syslinks("bcrypt", "ws2_32")
    end

    if is_config("target_type", "server") then
        add_defines("SVC_SERVER_EXPORTS")
        add_files("src/server/**.cpp")
        add_headerfiles("src/server/**.h")
    else
        add_deps("BeFM-Capture", {inherit = false})
        add_packages("miniaudio", "openal-soft")
        add_shflags("/DELAYLOAD:OpenAL32.dll", {force = true})
        add_syslinks("delayimp")
        add_files("src/client/**.cpp")
        add_headerfiles("src/client/**.h")
        if is_plat("windows") then
            add_syslinks("ole32", "uuid", "winmm", "user32")
            add_links("LeviLamina", {wholearchive = true})
        end
    end

    after_build(function (target)
        local function copy_tree(source, destination)
            if not os.isdir(source) then
                return
            end
            for _, file in ipairs(os.files(path.join(source, "**"))) do
                local dest = path.join(destination, path.relative(file, source))
                os.mkdir(path.directory(dest))
                os.cp(file, dest)
            end
        end
        local modDir = path.join(os.projectdir(), "bin", target:name())
        copy_tree(path.join(os.projectdir(), "assets", "lang"), path.join(modDir, "lang"))
        if is_config("target_type", "client") then
            local openal = path.join(target:pkg("openal-soft"):installdir(), "bin", "OpenAL32.dll")
            assert(os.isfile(openal), "Missing shared OpenAL Soft runtime")
            os.cp(openal, target:targetdir())
            os.cp(openal, modDir)
            os.cp(target:dep("BeFM-Capture"):targetfile(), modDir)
            copy_tree(path.join(os.projectdir(), "assets", "icons"), path.join(modDir, "icons"))
        end
    end)

-- Standalone external UDP voice relay server (zero BDS audio bandwidth!)
target("BeFM-Relay")
    set_default(false)
    set_kind("binary")
    set_languages("c++20")
    apply_common_windows_flags()
    add_deps("svc-core")
    add_packages("libopus", "nlohmann_json")
    add_includedirs("src", "include")
    add_files("src/relay/**.cpp")
    add_headerfiles("src/relay/**.h")
    if is_plat("windows") then
        add_syslinks("bcrypt", "ws2_32")
    end

-- Host unit tests for core + pure server/relay logic + Public API
target("svc-tests")
    set_default(false)
    set_kind("binary")
    set_languages("c++20")
    apply_common_windows_flags()
    add_defines("SVC_SERVER_EXPORTS")
    add_deps("svc-core")
    add_packages("libopus", "nlohmann_json")
    add_includedirs("src", "include", "tests")
    if is_config("target_type", "client") then
        add_defines("SVC_MANUAL_AUDIO")
        add_packages("miniaudio", "openal-soft")
        add_files("src/client/ClientVoiceManager.cpp", "src/client/audio/**.cpp")
        add_syslinks("ole32", "uuid", "winmm")
    end
    add_files(
        "tests/**.cpp",
        "src/server/ServerVoiceManager.cpp",
        "src/server/VoiceApiImpl.cpp",
        "src/relay/RelayServer.cpp"
    )
    if is_plat("windows") then
        add_syslinks("bcrypt", "ws2_32")
    end

-- Local benchmark, synthetic PCM only. Never opens audio devices.
if is_config("target_type", "client") then
    target("svc-load")
        set_default(false)
        set_kind("binary")
        set_languages("c++20")
        apply_common_windows_flags()
        add_defines("SVC_MANUAL_AUDIO", "SVC_SERVER_EXPORTS")
        add_deps("svc-core")
        add_packages("libopus", "nlohmann_json", "miniaudio", "openal-soft")
        add_includedirs("src", "include")
        add_files("bench/VoiceLoad.cpp", "src/server/ServerVoiceManager.cpp",
                  "src/client/ClientVoiceManager.cpp", "src/client/audio/**.cpp")
        add_syslinks("ole32", "uuid", "winmm", "bcrypt", "ws2_32")
end
