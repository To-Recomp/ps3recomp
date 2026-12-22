cmake_minimum_required(VERSION 3.20)
project(ps3recomp VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()
enable_testing()

function(ps3_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /wd4244 /wd4267 /wd4100)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-unused-parameter)
  endif()
endfunction()

# Header-only contract between generated code and the run-time.
add_library(ps3rt_abi INTERFACE)
target_include_directories(ps3rt_abi INTERFACE include)

# Front end: PPU decoder/emitter, ELF/PRX loader, NID database, analysis, code generation.
foreach(dir ppu src tools tests)
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${dir}/CMakeLists.txt)
    add_subdirectory(${dir})
  endif()
endforeach()

# Run-time (lv2, cell* HLE, RSX): owned by the run-time work, present when its directory is.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/runtime/CMakeLists.txt)
  add_subdirectory(runtime)
endif()
