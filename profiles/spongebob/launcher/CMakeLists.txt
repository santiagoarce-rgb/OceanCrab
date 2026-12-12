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
add_executable(OceanCrab main.cpp setup.cpp iso_image.cpp update.cpp ${LAUNCHER_PLATFORM})
target_compile_definitions(OceanCrab PRIVATE OCEANCRAB_VERSION="${OCEANCRAB_VERSION}"
                           OCEANCRAB_UPDATE_REPO="${OCEANCRAB_UPDATE_REPO}")
target_compile_options(OceanCrab PRIVATE -Wall -Wextra)
target_link_libraries(OceanCrab PRIVATE psprecomp_core spongebob_imgui ${SPONGEBOB_SDL2} Threads::Threads)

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
