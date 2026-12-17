# SpongeBob's Truth or Square (ULUS-10478) profile.
#
# Linux and Windows, Vulkan. The renderer, SDL platform layer and SAS audio are adapted
# from elmasas/lcs-recomp (MIT). Opción A: no FFmpeg — sceAtrac3plus is stubbed.

set(SPONGEBOB_PROFILE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

# Explicit source list (no GLOB) so we control exactly what compiles and keep
# GTA-specific files out of the build by default.
set(SPONGEBOB_HOST_SOURCES
    host/main.cpp
    host/spongebob_profile.cpp
    host/spongebob_profile.hpp
    host/spongebob_symbols.cpp
    host/spongebob_symbols.hpp
    host/ge_gpu_backend_vulkan.cpp
    host/ge_renderer.cpp
    host/display_window_sdl.cpp
    host/spongebob_render_config.cpp
    host/spongebob_post_process.cpp
    host/spongebob_accessibility.cpp
    host/spongebob_subtitles.cpp
    host/spongebob_cheats.cpp
    host/spongebob_difficulty.cpp
    host/spongebob_speedrun.cpp
    host/spongebob_achievements.cpp
    host/spongebob_gamepad.cpp
    host/spongebob_texture_pack.cpp
    host/spongebob_user_shader.cpp
    host/spongebob_photo.cpp
    host/spongebob_runtime_log.cpp
    host/spongebob_controls.cpp        # GTA camera/vehicle input — clean up in Fase 5
    host/spongebob_appearance.cpp
    host/spongebob_fly.cpp
    host/spongebob_camera_stick.cpp
    host/spongebob_savedata.cpp
    host/spongebob_adhoc.cpp
    host/spongebob_music.cpp
    host/spongebob_frame_limit.cpp
    host/spongebob_audio_output.cpp
    host/spongebob_sas.cpp
    host/spongebob_menu.cpp
    host/spongebob_keymap.cpp
    host/spongebob_world.cpp
    host/spongebob_level.cpp
    host/spongebob_cut_levels.cpp
    host/spongebob_pkg.cpp
    # The cut levels' collision is made from their scenery's meshes (decode_model).
    launcher/models.cpp
    launcher/animation.cpp
    host/spongebob_menu_tools.cpp
    host/spongebob_texture_inspector.cpp
    host/spongebob_coop.cpp
    host/spongebob_rooms.cpp
    host/spongebob_discord.cpp
    host/spongebob_puppet.cpp
    host/spongebob_shared_world.cpp
)

add_executable(SpongeBobNative ${SPONGEBOB_HOST_SOURCES})
target_include_directories(SpongeBobNative PRIVATE host)
target_compile_definitions(SpongeBobNative PRIVATE
    SPONGEBOB_ANALYSIS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/analysis")
target_link_libraries(SpongeBobNative PRIVATE psprecomp_core)

if(MSVC)
    target_compile_options(SpongeBobNative PRIVATE /W4 /permissive- /EHsc)
    target_link_options(SpongeBobNative PRIVATE /STACK:67108864)
endif()

find_package(Threads REQUIRED)
if(WIN32)
    # Cross-compiled from Linux with llvm-mingw: packaging/windows/build.sh.
    if(NOT MINGW)
        message(FATAL_ERROR "The Windows build needs llvm-mingw: packaging/windows/build.sh")
    endif()
    find_package(SDL2 REQUIRED CONFIG)
    set(SPONGEBOB_SDL2 SDL2::SDL2-static)
    include(FetchContent)
    FetchContent_Declare(vulkan_headers
        GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
        GIT_TAG v1.3.296
        GIT_SHALLOW TRUE)
    set(VULKAN_HEADERS_ENABLE_MODULE OFF)
    FetchContent_MakeAvailable(vulkan_headers)
    # The loader itself comes with the player's graphics driver.
    set(SPONGEBOB_VULKAN_IMPORTS ${CMAKE_CURRENT_BINARY_DIR}/libvulkan-1.a)
    add_custom_command(OUTPUT ${SPONGEBOB_VULKAN_IMPORTS}
        COMMAND ${CMAKE_DLLTOOL} -m i386:x86-64 -d ${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/vulkan-1.def -l ${SPONGEBOB_VULKAN_IMPORTS}
        DEPENDS host/vulkan/vulkan-1.def VERBATIM)
    add_custom_target(spongebob_vulkan_imports DEPENDS ${SPONGEBOB_VULKAN_IMPORTS})
    add_dependencies(SpongeBobNative spongebob_vulkan_imports)
    set(SPONGEBOB_VULKAN Vulkan::Headers ${SPONGEBOB_VULKAN_IMPORTS})
    add_compile_definitions(SDL_MAIN_HANDLED)
    target_compile_definitions(SpongeBobNative PRIVATE SDL_MAIN_HANDLED)
    target_link_libraries(SpongeBobNative PRIVATE ws2_32)
    target_link_options(SpongeBobNative PRIVATE -mwindows -Wl,--stack,67108864)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
    pkg_check_modules(VULKAN REQUIRED IMPORTED_TARGET vulkan)
    set(SPONGEBOB_SDL2 PkgConfig::SDL2)
    set(SPONGEBOB_VULKAN PkgConfig::VULKAN)
endif()

# Enable the Vulkan GE backend (ge_gpu_backend_vulkan.cpp is guarded by this).
target_compile_definitions(SpongeBobNative PRIVATE SPONGEBOB_VULKAN_GE_BACKEND=1)
target_link_libraries(SpongeBobNative PRIVATE
    ${SPONGEBOB_SDL2} ${SPONGEBOB_VULKAN} Threads::Threads)

# Dear ImGui (MIT) for the F1 enhancements menu, drawn with the SDL_Renderer or
# (when the GE backend presents to the window) Vulkan backend. Pinned tag.
include(FetchContent)
# glslang (BSD-3) compiles the player's own shaders at run time (spongebob_user_shader.cpp). Pinned tag,
# static, only the GLSL front end and the SPIR-V back end.
FetchContent_Declare(glslang
    GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
    GIT_TAG 15.1.0
    GIT_SHALLOW TRUE)
set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
set(ENABLE_CTEST OFF CACHE BOOL "" FORCE)
set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
set(_spongebob_shared_libs ${BUILD_SHARED_LIBS})
set(BUILD_SHARED_LIBS OFF)
FetchContent_MakeAvailable(glslang)
set(BUILD_SHARED_LIBS ${_spongebob_shared_libs})
target_link_libraries(SpongeBobNative PRIVATE glslang SPIRV glslang-default-resource-limits)

FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.9b
    GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(imgui)
# Texture packs read PNGs (spongebob_texture_pack.cpp): stb_image, public domain.
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG 21866938dc8288aec83f31bb02e655a0d3847cd7)
FetchContent_MakeAvailable(stb)
target_include_directories(SpongeBobNative SYSTEM PRIVATE ${stb_SOURCE_DIR})
add_library(spongebob_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer2.cpp)
target_include_directories(spongebob_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(spongebob_imgui PUBLIC ${SPONGEBOB_SDL2})
# Its own library: the launcher shares spongebob_imgui and needs no Vulkan.
add_library(spongebob_imgui_vulkan STATIC ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
target_link_libraries(spongebob_imgui_vulkan PUBLIC spongebob_imgui ${SPONGEBOB_VULKAN})
target_link_libraries(SpongeBobNative PRIVATE spongebob_imgui spongebob_imgui_vulkan)

# Compile ge.vert/ge.frag (and post.vert/post.frag) to SPIR-V with glslangValidator and embed them as
# a generated header (ge_spv.hpp) that ge_gpu_backend_vulkan.cpp includes.
find_program(SPONGEBOB_GLSLANG NAMES glslangValidator glslang REQUIRED)
set(SPONGEBOB_GE_SPV_HEADER ${CMAKE_CURRENT_BINARY_DIR}/generated/vulkan/ge_spv.hpp)
add_custom_command(
    OUTPUT ${SPONGEBOB_GE_SPV_HEADER}
    COMMAND ${CMAKE_COMMAND}
        -DGLSLANG=${SPONGEBOB_GLSLANG}
        -DVERT=${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/ge.vert
        -DFRAG=${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/ge.frag
        -DPOST_VERT=${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/post.vert
        -DPOST_FRAG=${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/post.frag
        -DOUT=${SPONGEBOB_GE_SPV_HEADER}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/embed_spirv.cmake
    DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/ge.vert
        ${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/ge.frag
        ${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/post.vert
        ${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/post.frag
        ${CMAKE_CURRENT_SOURCE_DIR}/host/vulkan/embed_spirv.cmake
    COMMENT "Compiling Vulkan GE shaders"
    VERBATIM)
add_custom_target(spongebob_ge_spirv DEPENDS ${SPONGEBOB_GE_SPV_HEADER})
# The subtitles' font: Roboto Medium from Dear ImGui's misc/fonts (Apache License 2.0).
set(SPONGEBOB_FONT_HEADER ${CMAKE_CURRENT_BINARY_DIR}/generated/fonts/subtitle_font.hpp)
add_custom_command(
    OUTPUT ${SPONGEBOB_FONT_HEADER}
    COMMAND ${CMAKE_COMMAND} -DFONT=${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf -DOUT=${SPONGEBOB_FONT_HEADER}
        -DNAME=kSubtitleFont -P ${CMAKE_CURRENT_SOURCE_DIR}/host/embed_font.cmake
    DEPENDS ${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf ${CMAKE_CURRENT_SOURCE_DIR}/host/embed_font.cmake
    COMMENT "Embedding the subtitle font"
    VERBATIM)
add_custom_target(spongebob_subtitle_font DEPENDS ${SPONGEBOB_FONT_HEADER})
add_dependencies(SpongeBobNative spongebob_ge_spirv spongebob_subtitle_font)
target_include_directories(SpongeBobNative BEFORE PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/host/ge_gpu_backend_vulkan.cpp
    PROPERTIES OBJECT_DEPENDS ${SPONGEBOB_GE_SPV_HEADER})
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/host/spongebob_subtitles.cpp
    PROPERTIES OBJECT_DEPENDS ${SPONGEBOB_FONT_HEADER})

# Online co-op compares both computers' memory: no fused multiply-add in host code that writes it.
set_source_files_properties(host/spongebob_camera_stick.cpp PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

set(OCEANCRAB_VERSION "0.80.0")
# Online co-op's room codes (server/rooms). Empty = the project's server; "off" = join by address only.
set(OCEANCRAB_ROOM_SERVER "" CACHE STRING "Room server for online co-op codes (empty: the project's; off: none)")
set(oceancrab_room_server "${OCEANCRAB_ROOM_SERVER}")
if(oceancrab_room_server STREQUAL "")
    set(oceancrab_room_server "http://oceancrab-rooms.oceancrab-rooms.workers.dev")
elseif(oceancrab_room_server STREQUAL "off")
    set(oceancrab_room_server "")
endif()
# Discord Rich Presence (host/spongebob_discord.cpp): the Discord application. "off" = none.
set(OCEANCRAB_DISCORD_APP_ID "1581459958707261492" CACHE STRING "Discord application id for Rich Presence (off: none)")
set(oceancrab_discord_app_id "${OCEANCRAB_DISCORD_APP_ID}")
if(oceancrab_discord_app_id STREQUAL "off")
    set(oceancrab_discord_app_id "")
endif()
set_source_files_properties(host/spongebob_menu.cpp host/spongebob_coop.cpp host/spongebob_rooms.cpp host/spongebob_discord.cpp host/spongebob_adhoc.cpp PROPERTIES
    COMPILE_DEFINITIONS "OCEANCRAB_VERSION=\"${OCEANCRAB_VERSION}\";OCEANCRAB_ROOM_SERVER=\"${oceancrab_room_server}\";OCEANCRAB_DISCORD_APP_ID=\"${oceancrab_discord_app_id}\"")

# SPONGEBOB_LAUNCHER: the distributable build (packaging/appimage). Nothing from
# the game is linked: the launcher compiles it on the player's machine as a shared
# library that resolves psprecomp_core's symbols from SpongeBobNative.
option(SPONGEBOB_LAUNCHER "Build the launcher, and the game to load its code at run time" OFF)
if(SPONGEBOB_LAUNCHER)
    target_compile_definitions(SpongeBobNative PRIVATE SPONGEBOB_GAME_LIBRARY=1)
    set_target_properties(SpongeBobNative PROPERTIES ENABLE_EXPORTS ON)
    if(WIN32)
        # What the game's library links against (launcher/setup.cpp).
        set_target_properties(SpongeBobNative PROPERTIES ARCHIVE_OUTPUT_NAME game-imports IMPORT_PREFIX "" IMPORT_SUFFIX ".a")
        target_link_options(SpongeBobNative PRIVATE -Wl,--export-all-symbols)
    else()
        target_link_libraries(SpongeBobNative PRIVATE ${CMAKE_DL_LIBS} -Wl,--no-as-needed m)
    endif()
    add_subdirectory(launcher)
    return()
endif()

# Generated AOT corpus (empty until Fase 5 runs the code generator).
file(GLOB SPONGEBOB_GENERATED CONFIGURE_DEPENDS generated/*.cpp)
if(SPONGEBOB_GENERATED)
    add_library(spongebob_generated STATIC ${SPONGEBOB_GENERATED})
    target_include_directories(spongebob_generated PRIVATE host)
    target_link_libraries(spongebob_generated PUBLIC psprecomp_core)
    target_compile_options(spongebob_generated PRIVATE -O2)
    target_link_libraries(SpongeBobNative PRIVATE spongebob_generated)
else()
    target_compile_definitions(SpongeBobNative PRIVATE SPONGEBOB_NO_GENERATED)
endif()
