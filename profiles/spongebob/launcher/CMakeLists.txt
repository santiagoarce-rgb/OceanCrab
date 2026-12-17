# The OceanCrab launcher: reads the player's own disc image, compiles the game
# on their machine and starts it. Install layout (the AppImage's usr/):
#   bin/OceanCrab  libexec/oceancrab/{SpongeBobNative,psp_recomp}  share/oceancrab/

# The generated code must see the same definitions as the engine: they change
# inline code in the shared headers.
get_directory_property(SPONGEBOB_DEFINITIONS COMPILE_DEFINITIONS)
set(SPONGEBOB_GAME_FLAGS "")
foreach(definition IN LISTS SPONGEBOB_DEFINITIONS)
    string(APPEND SPONGEBOB_GAME_FLAGS "-D${definition}\n")
endforeach()
file(GENERATE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/game-flags.txt CONTENT "${SPONGEBOB_GAME_FLAGS}")

if(WIN32)
    set(LAUNCHER_PLATFORM platform_windows.cpp)
else()
    set(LAUNCHER_PLATFORM platform_linux.cpp)
endif()
# Where "Check for updates" looks: a GitHub repository (owner/name), or "off".
set(OCEANCRAB_UPDATE_REPO "santiagoarce-rgb/OceanCrab" CACHE STRING "GitHub repository the launcher updates from (off: no updates)")
# models.cpp: the model viewer; it reads the packages with the engine's own code.
add_executable(OceanCrab main.cpp setup.cpp iso_image.cpp update.cpp media.cpp models.cpp animation.cpp export.cpp history.cpp archive.cpp texts.cpp collection.cpp unused.cpp extract.cpp
               ${CMAKE_CURRENT_SOURCE_DIR}/../host/spongebob_pkg.cpp ${LAUNCHER_PLATFORM})
target_include_directories(OceanCrab PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../host)
target_compile_definitions(OceanCrab PRIVATE OCEANCRAB_VERSION="${OCEANCRAB_VERSION}"
                           OCEANCRAB_UPDATE_REPO="${OCEANCRAB_UPDATE_REPO}")
target_compile_options(OceanCrab PRIVATE -Wall -Wextra)
target_link_libraries(OceanCrab PRIVATE psprecomp_core spongebob_imgui ${SPONGEBOB_SDL2} Threads::Threads)

# The disc's pictures (PIC1.PNG, ICON0.PNG): stb_image, public domain.
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG 21866938dc8288aec83f31bb02e655a0d3847cd7)
FetchContent_MakeAvailable(stb)
target_include_directories(OceanCrab SYSTEM PRIVATE ${stb_SOURCE_DIR})

# The XMB animation and music, and the movie player (media.hpp): FFmpeg, found
# with pkg-config (packaging/ffmpeg/build.sh makes a small one). AUTO: when found.
set(OCEANCRAB_FFMPEG AUTO CACHE STRING "Play the disc's animation, music and movies with FFmpeg (ON, OFF or AUTO)")
if(NOT OCEANCRAB_FFMPEG STREQUAL "OFF")
    find_package(PkgConfig)
    if(PkgConfig_FOUND)
        pkg_check_modules(OCEANCRAB_AV IMPORTED_TARGET libavformat libavcodec libswscale libswresample libavutil)
    endif()
    if(OCEANCRAB_AV_FOUND)
        target_compile_definitions(OceanCrab PRIVATE OCEANCRAB_MEDIA=1)
        target_link_libraries(OceanCrab PRIVATE PkgConfig::OCEANCRAB_AV)
        message(STATUS "Launcher media: FFmpeg ${OCEANCRAB_AV_libavcodec_VERSION}")
    elseif(OCEANCRAB_FFMPEG STREQUAL "ON")
        message(FATAL_ERROR "OCEANCRAB_FFMPEG=ON, but FFmpeg was not found (pkg-config)")
    else()
        message(STATUS "Launcher media: no FFmpeg (pictures only)")
    endif()
endif()

if(WIN32)
    # Install layout: OceanCrab.exe  engine/  share/
    set(LAUNCHER_BIN .)
    set(LAUNCHER_ENGINE engine)
    set(LAUNCHER_SHARE share)
    target_link_libraries(OceanCrab PRIVATE comdlg32 ole32 shell32 uuid)
    # No console window, and nothing else to carry next to it.
    target_link_options(OceanCrab PRIVATE -mwindows -static)
    target_link_options(psp_recomp PRIVATE -static)
    foreach(program OceanCrab psp_recomp SpongeBobNative)
        target_sources(${program} PRIVATE ${CMAKE_SOURCE_DIR}/packaging/windows/oceancrab.rc)
    endforeach()
else()
    set(LAUNCHER_BIN bin)
    set(LAUNCHER_ENGINE libexec/oceancrab)
    set(LAUNCHER_SHARE share/oceancrab)
    set_target_properties(OceanCrab PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
    set_target_properties(SpongeBobNative PROPERTIES INSTALL_RPATH "$ORIGIN/../../lib")
endif()
install(TARGETS OceanCrab RUNTIME DESTINATION ${LAUNCHER_BIN})
# ARCHIVE (Windows): what the compiled game links against.
install(TARGETS SpongeBobNative psp_recomp RUNTIME DESTINATION ${LAUNCHER_ENGINE} ARCHIVE DESTINATION ${LAUNCHER_ENGINE})
install(DIRECTORY ${CMAKE_SOURCE_DIR}/include/psprecomp DESTINATION ${LAUNCHER_SHARE}/include)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/game-flags.txt DESTINATION ${LAUNCHER_SHARE})
install(FILES logo.bmp icon.bmp DESTINATION ${LAUNCHER_SHARE})
install(FILES ${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf DESTINATION ${LAUNCHER_SHARE})
