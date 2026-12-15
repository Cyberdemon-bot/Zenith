add_rules("mode.debug", "mode.release")
set_warnings("all", "extra")

add_rules("plugin.compile_commands.autoupdate", {outputdir = "build"})

target("ZenithCore")
    set_kind("static")
    set_languages("cxx20")

    if is_mode("debug") then
        add_defines("ZENITH_DEBUG", {public = true})
        add_defines("ZN_ENABLE_ASSERT", {public = true})
        set_symbols("debug")
    end

    if is_mode("release") then
        set_optimize("fastest")   
    end

    set_pcxxheader("src/znpch.h")
    add_files("src/Zenith/**.cpp")
    remove_files("src/Zenith/Tools/**.cpp")
    add_includedirs("src", {public = true})

target("ZenithTools")
    set_kind("static")
    set_languages("cxx20")
    add_deps("ZenithCore")

    if is_mode("debug") then
        set_symbols("debug")
    end

    if is_mode("release") then
        set_optimize("fastest")
    end

    set_pcxxheader("src/znpch.h")
    add_files("src/Zenith/Tools/**.cpp")
    add_includedirs("src", {public = true})

target("main")
    set_kind("binary")
    set_languages("cxx20")
    add_deps("ZenithCore", "ZenithTools")
    set_rundir("$(projectdir)")
    add_files("src/main.cpp")
    add_includedirs("src")

target("TestWorker")
    set_kind("binary")
    set_languages("cxx20")
    add_deps("ZenithCore", "ZenithTools")

    if is_mode("debug") then
        set_symbols("debug")
    end

    if is_mode("release") then
        set_optimize("fastest")
    end

    set_rundir("$(projectdir)")
    add_files("test/worker/**.cpp")
    add_includedirs("src", "test/worker")
