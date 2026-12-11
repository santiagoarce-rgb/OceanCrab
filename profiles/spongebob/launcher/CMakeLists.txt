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

add_executable(OceanCrab main.cpp setup.cpp iso_image.cpp)
target_compile_definitions(OceanCrab PRIVATE OCEANCRAB_VERSION="${OCEANCRAB_VERSION}")
target_compile_options(OceanCrab PRIVATE -Wall -Wextra)
target_link_libraries(OceanCrab PRIVATE psprecomp_core spongebob_imgui PkgConfig::SDL2 Threads::Threads)

install(TARGETS OceanCrab RUNTIME DESTINATION bin)
install(TARGETS SpongeBobNative psp_recomp RUNTIME DESTINATION libexec/oceancrab)
set_target_properties(OceanCrab PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
set_target_properties(SpongeBobNative PROPERTIES INSTALL_RPATH "$ORIGIN/../../lib")
install(DIRECTORY ${CMAKE_SOURCE_DIR}/include/psprecomp DESTINATION share/oceancrab/include)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/game-flags.txt DESTINATION share/oceancrab)
install(FILES logo.bmp icon.bmp DESTINATION share/oceancrab)
install(FILES ${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf DESTINATION share/oceancrab)
