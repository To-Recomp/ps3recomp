# Builds the runner linked with a translated game: `ps3-game` (the same program as `ps3-run` linked with the game).
# Used by scripts/build-windows.sh (cross build with Zig) and works as well for a native build:
#
#   cmake -S tools/game-project -B <build dir> -DPS3GEN_DIR=<ps3-gen output> [-DPS3RT_FETCH_SDL=ON] [-DCMAKE_TOOLCHAIN_FILE=cmake/zig-toolchain.cmake]
#
# PS3GEN_DIR is the folder `ps3-gen` wrote (it holds CMakeLists.txt defining `ps3game_generated`).
cmake_minimum_required(VERSION 3.20)
project(ps3game CXX)
set(PS3GEN_DIR "" CACHE PATH "Output folder of ps3-gen")
if(NOT PS3GEN_DIR OR NOT EXISTS "${PS3GEN_DIR}/CMakeLists.txt")
  message(FATAL_ERROR "set -DPS3GEN_DIR=<the folder ps3-gen wrote> (it must hold CMakeLists.txt)")
endif()
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
get_filename_component(PS3RECOMP_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
add_subdirectory(${PS3RECOMP_DIR} ps3recomp EXCLUDE_FROM_ALL)
add_subdirectory(${PS3GEN_DIR} generated EXCLUDE_FROM_ALL)
add_executable(ps3-game ${PS3RECOMP_DIR}/tools/ps3-run/main.cpp)
target_link_libraries(ps3-game PRIVATE ps3rt_runner ps3game_generated)
if(WIN32 AND NOT MSVC)
  # the console subsystem keeps stdout/stderr for the logs; a window is created by SDL either way
  target_link_options(ps3-game PRIVATE -static)
endif()
