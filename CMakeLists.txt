cmake_minimum_required(VERSION 3.24)
project(roblox_external LANGUAGES CXX)

enable_language(RC)
set(MOCHA_ICON_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets/mocha.ico")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/assets/app.rc.in"
               "${CMAKE_CURRENT_BINARY_DIR}/mocha_icon.rc" @ONLY)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# ---------------------------------------------------------------------------------------------
# Rust core (core/): configuration document + frame telemetry, linked as a static library so the
# shipped binary stays a single exe. Built with cargo before the overlay links.
# ---------------------------------------------------------------------------------------------
option(MOCHA_RUST_CORE "Build and link the Rust core" ON)

if(MOCHA_RUST_CORE)
    set(CARGO_EXECUTABLE "" CACHE FILEPATH "cargo.exe used to build core/. Empty = auto-detect.")

    # A cargo that answers --version is the only one worth using. The rustup shims in ~/.cargo/bin
    # can be present but not executable (they fail with "cannot execute" while the toolchain's own
    # binaries work), so detect by running it, not by finding a file name.
    function(mocha_cargo_works candidate result)
        set(${result} FALSE PARENT_SCOPE)
        if(NOT candidate)
            return()
        endif()
        execute_process(COMMAND "${candidate}" --version
                        RESULT_VARIABLE code OUTPUT_QUIET ERROR_QUIET)
        if(code EQUAL 0)
            set(${result} TRUE PARENT_SCOPE)
        endif()
    endfunction()

    set(_ill_cargo "")
    if(CARGO_EXECUTABLE)
        mocha_cargo_works("${CARGO_EXECUTABLE}" _ill_ok)
        if(NOT _ill_ok)
            message(FATAL_ERROR "CARGO_EXECUTABLE=${CARGO_EXECUTABLE} does not run (--version failed).")
        endif()
        set(_ill_cargo "${CARGO_EXECUTABLE}")
    else()
        find_program(_ill_found_cargo NAMES cargo)
        mocha_cargo_works("${_ill_found_cargo}" _ill_ok)
        if(_ill_ok)
            set(_ill_cargo "${_ill_found_cargo}")
        else()
            # Fall back to any installed toolchain's own cargo.
            file(GLOB _ill_toolchains "$ENV{USERPROFILE}/.rustup/toolchains/*/bin/cargo.exe")
            foreach(_candidate ${_ill_toolchains})
                mocha_cargo_works("${_candidate}" _ill_ok)
                if(_ill_ok)
                    set(_ill_cargo "${_candidate}")
                    break()
                endif()
            endforeach()
        endif()
    endif()

    if(NOT _ill_cargo)
        message(FATAL_ERROR
            "The Rust core is enabled but no working cargo was found.\n"
            "Install Rust, or configure with -DCARGO_EXECUTABLE=C:/path/to/cargo.exe,\n"
            "or build without it with -DMOCHA_RUST_CORE=OFF.")
    endif()

    # rustc is taken from the same directory as cargo: that is what makes this work when the PATH
    # shims are broken.
    get_filename_component(_ill_cargo_dir "${_ill_cargo}" DIRECTORY)
    set(_ill_rustc "${_ill_cargo_dir}/rustc.exe")
    if(NOT EXISTS "${_ill_rustc}")
        set(_ill_rustc "")
    endif()

    set(_ill_core_dir "${CMAKE_CURRENT_SOURCE_DIR}/core")
    set(_ill_core_target "${CMAKE_CURRENT_BINARY_DIR}/rust")
    set(_ill_core_lib "${_ill_core_target}/release/mocha_core.lib")

    if(_ill_rustc)
        set(_ill_rust_env RUSTC=${_ill_rustc})
    else()
        set(_ill_rust_env)
    endif()

    file(GLOB_RECURSE _ill_core_sources CONFIGURE_DEPENDS
         "${_ill_core_dir}/src/*.rs" "${_ill_core_dir}/Cargo.toml")

    add_custom_command(
        OUTPUT "${_ill_core_lib}"
        COMMAND ${CMAKE_COMMAND} -E env ${_ill_rust_env}
                CARGO_TARGET_DIR=${_ill_core_target}
                "${_ill_cargo}" build --release --manifest-path "${_ill_core_dir}/Cargo.toml"
        DEPENDS ${_ill_core_sources}
        WORKING_DIRECTORY "${_ill_core_dir}"
        COMMENT "cargo build --release (mocha_core)"
        VERBATIM)

    add_custom_target(mocha_core_rust DEPENDS "${_ill_core_lib}")

    add_library(mocha_core STATIC IMPORTED GLOBAL)
    set_target_properties(mocha_core PROPERTIES IMPORTED_LOCATION "${_ill_core_lib}")
endif()

include(FetchContent)

FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.8
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imgui)

add_library(imgui_backend STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
)
target_include_directories(imgui_backend PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)
target_compile_definitions(imgui_backend PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)

add_executable(roblox_external WIN32
    ${CMAKE_CURRENT_BINARY_DIR}/mocha_icon.rc
    src/main.cpp
    src/app.cpp
    src/app.hpp
    src/overlay.cpp
    src/overlay.hpp
    src/target.cpp
    src/target.hpp
    src/config.cpp
    src/config.hpp
    src/theme.cpp
    src/theme.hpp
    src/game.cpp
    src/game.hpp
    src/movement.cpp
    src/movement.hpp
    src/freecam.cpp
    src/freecam.hpp
    src/esp.cpp
    src/esp.hpp
    src/exploits.cpp
    src/exploits.hpp
    src/aim.cpp
    src/aim.hpp
    src/humanizer.cpp
    src/humanizer.hpp
    src/aimtest.cpp
    src/aimtest.hpp
    src/trigger.cpp
    src/trigger.hpp
    src/jump.cpp
    src/jump.hpp
    src/friends.cpp
    src/friends.hpp
    src/parts.hpp
    src/events.hpp
    src/hitsound.cpp
    src/hitsound.hpp
    src/bullettracer.cpp
    src/bullettracer.hpp
    src/hover.cpp
    src/hover.hpp
    src/hitmarker.cpp
    src/hitmarker.hpp
    src/notifications.cpp
    src/notifications.hpp
    src/radar.cpp
    src/radar.hpp
    src/performance.cpp
    src/performance.hpp
    src/playerlist.cpp
    src/playerlist.hpp
    src/presence.cpp
    src/presence.hpp
    src/waypoints.cpp
    src/waypoints.hpp
    src/autoclicker.cpp
    src/autoclicker.hpp
    src/crosshair.cpp
    src/crosshair.hpp
    src/watermark.cpp
    src/watermark.hpp
    src/figure.cpp
    src/figure.hpp
    src/keybind.cpp
    src/keybind.hpp
    src/crashlog.cpp
    src/crashlog.hpp
    src/updater.cpp
    src/updater.hpp
    src/kernel.cpp
    src/syscall.cpp
    src/kernel.hpp
    src/kernel_proto.hpp
    src/live_offsets.cpp
    src/live_offsets.hpp
    src/offsets_roblox.hpp
)

target_compile_definitions(roblox_external PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
)
set_target_properties(roblox_external PROPERTIES OUTPUT_NAME "mocha")
target_include_directories(roblox_external PRIVATE src)
target_link_libraries(roblox_external PRIVATE
    imgui_backend
    d3d11
    dxgi
    dwmapi
    psapi
    shell32
    winmm
    # The bottom-right figure decodes its PNG with WIC and picks files with the common dialog.
    windowscodecs
    ole32
    comdlg32
    # GitHub release check / in-place update.
    winhttp
)

if(MOCHA_RUST_CORE)
    target_include_directories(roblox_external PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/core")
    target_link_libraries(roblox_external PRIVATE
        mocha_core
        # Rust's std pulls these in on the MSVC target; naming them here keeps the link explicit.
        ntdll
        userenv
        ws2_32
        bcrypt
        advapi32
        # WaitOnAddress / WakeByAddress* (std sync primitives, e.g. OnceLock in the FFI).
        Synchronization
    )
    add_dependencies(roblox_external mocha_core_rust)
    target_compile_definitions(roblox_external PRIVATE MOCHA_HAVE_RUST_CORE=1)
endif()

# roblox_quick: the lean external. One panel with silent aim and ESP, built from the same tested
# core modules as roblox_external (target, chain, entity scan, aim/silent write paths, ESP draw,
# overlay) with src/quick/main.cpp as the only new source. No movement, triggerbot, radar, world
# edits or config persistence.
add_executable(roblox_quick WIN32
    src/quick/main.cpp
    src/keybind.cpp
    src/keybind.hpp
    src/overlay.cpp
    src/overlay.hpp
    src/target.cpp
    src/target.hpp
    src/game.cpp
    src/game.hpp
    src/aim.cpp
    src/aim.hpp
    src/esp.cpp
    src/esp.hpp
    src/humanizer.cpp
    src/humanizer.hpp
    src/live_offsets.cpp
    src/live_offsets.hpp
    src/kernel.cpp
    src/kernel.hpp
    src/syscall.cpp
    src/syscall.hpp
    src/friends.cpp
    src/friends.hpp
    src/parts.hpp
    src/offsets_roblox.hpp
)
target_compile_definitions(roblox_quick PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
)
set_target_properties(roblox_quick PROPERTIES OUTPUT_NAME "mocha_quick")
target_include_directories(roblox_quick PRIVATE src)
target_link_libraries(roblox_quick PRIVATE
    imgui_backend
    d3d11
    dxgi
    dwmapi
    psapi
    shell32
    winmm
)
if(MOCHA_RUST_CORE)
    # aim.cpp calls Friends::IsFriend; friends.cpp keeps its list in the Rust core.
    target_include_directories(roblox_quick PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/core")
    target_link_libraries(roblox_quick PRIVATE
        mocha_core
        ntdll
        userenv
        ws2_32
        bcrypt
        advapi32
        Synchronization
    )
    add_dependencies(roblox_quick mocha_core_rust)
else()
    message(FATAL_ERROR "roblox_quick needs the Rust core (friends.cpp); build with -DMOCHA_RUST_CORE=ON.")
endif()
# Same runtime offset table the full tool loads: a table for another build is ignored, never used.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/offsets.live.ini")
    add_custom_command(TARGET roblox_quick POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/offsets.live.ini"
            "$<TARGET_FILE_DIR:roblox_quick>/offsets.live.ini"
        VERBATIM)
endif()

# MOCHA loader: a separate launcher that starts the overlay with --mode usermode|kernel.

# It never touches the game; it only probes the driver and spawns the overlay next to it.
add_executable(mocha_loader WIN32
    ${CMAKE_CURRENT_BINARY_DIR}/mocha_icon.rc
    src/loader/main.cpp
    src/loader/ui.cpp
    src/loader/ui.hpp
    src/loader/core.cpp
    src/loader/core.hpp
    src/kernel_proto.hpp
)
target_compile_definitions(mocha_loader PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
)
target_include_directories(mocha_loader PRIVATE src src/loader)
target_link_libraries(mocha_loader PRIVATE
    imgui_backend
    d3d11
    dxgi
    dwmapi
    shell32
    psapi
)


add_executable(rbxscan tools/rbxscan.cpp)
target_compile_definitions(rbxscan PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(rbxscan PRIVATE psapi)

add_executable(rbxdump tools/rbxdump.cpp src/live_offsets.cpp src/live_offsets.hpp)
target_compile_definitions(rbxdump PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_include_directories(rbxdump PRIVATE src)
target_link_libraries(rbxdump PRIVATE psapi)

# Ship the runtime offset table next to the overlay, which is where LiveOffsets looks.
# A table for a build other than the running client is ignored by the loader.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/offsets.live.ini")
    add_custom_command(TARGET roblox_external POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/offsets.live.ini"
            "$<TARGET_FILE_DIR:roblox_external>/offsets.live.ini"
        VERBATIM)
endif()

# Ship the character figure next to the overlay, which is where Figure::DefaultPath looks.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/figure_girl.png")
    add_custom_command(TARGET roblox_external POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "$<TARGET_FILE_DIR:roblox_external>/assets"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/figure_girl.png"
            "$<TARGET_FILE_DIR:roblox_external>/assets/figure_girl.png"
        VERBATIM)
endif()

# Ship the Mocha brand mark next to the overlay, which is where Figure::SealPath looks. Without this the
# menu and the top pill fall back to the vector cup glyph instead of the shipped stamp.
foreach(_ill_seal IN ITEMS "mocha_mark" "mocha")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_ill_seal}.png")
        add_custom_command(TARGET roblox_external POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "$<TARGET_FILE_DIR:roblox_external>/assets"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/assets/${_ill_seal}.png"
                "$<TARGET_FILE_DIR:roblox_external>/assets/${_ill_seal}.png"
            VERBATIM)
    endif()
endforeach()

set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT roblox_external)
