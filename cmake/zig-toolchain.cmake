# CMake toolchain file: build for a target with Zig's clang on any host that can run Zig. This is how the Windows build of a
# translated game is made from Linux (scripts/build-windows.sh): no Visual Studio, no MinGW install.
#
#   PS3RT_ZIG=/path/to/zig PS3RT_ZIG_TARGET=x86_64-windows-gnu cmake -S ... -DCMAKE_TOOLCHAIN_FILE=cmake/zig-toolchain.cmake ...
#
# Read from the environment (or -D...):
#   PS3RT_ZIG          the zig executable (required; scripts/fetch-zig.sh downloads the pinned release)
#   PS3RT_ZIG_TARGET   Zig's target triple: x86_64-windows-gnu, or x86_64-linux-gnu.<glibc version> (required)
#   PS3RT_ZIG_HOST_INCLUDE  Linux only: ";"-separated host include folders appended after Zig's libc headers (-idirafter),
#                    for the headers only the build machine has (X11, Wayland, ALSA ... that SDL compiles against and
#                    opens with dlopen at run time). Default: /usr/include and its multiarch subfolder.
# The target is baseline x86-64: no -mcpu=native.
foreach(_v PS3RT_ZIG PS3RT_ZIG_TARGET PS3RT_ZIG_HOST_INCLUDE)
  if(NOT DEFINED ${_v} OR "${${_v}}" STREQUAL "")
    set(${_v} "$ENV{${_v}}")
  endif()
endforeach()
if(NOT PS3RT_ZIG)
  message(FATAL_ERROR "set PS3RT_ZIG (environment or -DPS3RT_ZIG=) to the zig executable")
endif()
if(NOT PS3RT_ZIG_TARGET)
  message(FATAL_ERROR "set PS3RT_ZIG_TARGET (environment or -DPS3RT_ZIG_TARGET=), e.g. x86_64-windows-gnu or x86_64-linux-gnu.2.31")
endif()
file(TO_CMAKE_PATH "${PS3RT_ZIG}" PS3RT_ZIG)

if(PS3RT_ZIG_TARGET MATCHES "windows")
  set(CMAKE_SYSTEM_NAME Windows)
  set(CMAKE_SYSTEM_PROCESSOR AMD64)
  # There is no resource compiler in Zig's package; nothing here needs one.
  set(CMAKE_RC_COMPILER_WORKS TRUE)
elseif(PS3RT_ZIG_TARGET MATCHES "^x86_64-linux")
  set(CMAKE_SYSTEM_NAME Linux)
  set(CMAKE_SYSTEM_PROCESSOR x86_64)
else()
  message(FATAL_ERROR "PS3RT_ZIG_TARGET ${PS3RT_ZIG_TARGET}: only x86_64-windows-gnu and x86_64-linux-gnu.<glibc> are supported")
endif()

if(CMAKE_HOST_WIN32)
  set(CMAKE_C_COMPILER "${PS3RT_ZIG}")
  set(CMAKE_C_COMPILER_ARG1 "cc")
  set(CMAKE_CXX_COMPILER "${PS3RT_ZIG}")
  set(CMAKE_CXX_COMPILER_ARG1 "c++")
  # CMake before 3.30 does not hand the "cc"/"c++" argument to the projects it builds to test the compiler.
  list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES CMAKE_C_COMPILER_ARG1 CMAKE_CXX_COMPILER_ARG1)
else()
  # Older CMake (Ubuntu 22.04 has 3.22) loses the "cc"/"c++" argument in its compiler tests: use two one-line scripts.
  foreach(_lang cc c++)
    set(_wrapper "${CMAKE_BINARY_DIR}/ps3rt-zig/zig-${_lang}")
    file(WRITE "${_wrapper}" "#!/bin/sh\nexec \"${PS3RT_ZIG}\" ${_lang} \"$@\"\n")
    file(CHMOD "${_wrapper}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
  endforeach()
  set(CMAKE_C_COMPILER "${CMAKE_BINARY_DIR}/ps3rt-zig/zig-cc")
  set(CMAKE_CXX_COMPILER "${CMAKE_BINARY_DIR}/ps3rt-zig/zig-c++")
endif()
set(_zig_flags "-target ${PS3RT_ZIG_TARGET}")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  if(NOT PS3RT_ZIG_HOST_INCLUDE)
    foreach(_d /usr/include /usr/include/x86_64-linux-gnu)
      if(IS_DIRECTORY "${_d}")
        list(APPEND PS3RT_ZIG_HOST_INCLUDE "${_d}")
      endif()
    endforeach()
  endif()
  # Zig is not a compiler CMake can ask where the distribution keeps its libraries: Debian and Ubuntu use
  # /usr/lib/x86_64-linux-gnu. SDL3 looks there for X11, ALSA ... to know which drivers to build (it opens them with
  # dlopen at run time, it does not link them).
  set(CMAKE_LIBRARY_ARCHITECTURE x86_64-linux-gnu)
  foreach(_d ${PS3RT_ZIG_HOST_INCLUDE})
    string(APPEND _zig_flags " -idirafter ${_d}")
  endforeach()
endif()
set(CMAKE_C_FLAGS_INIT "${_zig_flags}")
set(CMAKE_CXX_FLAGS_INIT "${_zig_flags}")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-target ${PS3RT_ZIG_TARGET}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-target ${PS3RT_ZIG_TARGET}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "-target ${PS3RT_ZIG_TARGET}")
# Static libraries: `zig ar` (archives go through the same tool on every host). `ar qc` APPENDS to an archive that exists: CMake's own
# rule deletes the old file first, and replacing the rule drops that, so a second build into the same folder piled the new objects behind
# the old ones. The linker takes the first member that defines a symbol, so every rebuild of a library kept linking the objects of the
# first build (a Windows game that went on running code from a day earlier). The old archive is removed first.
set(CMAKE_C_CREATE_STATIC_LIBRARY "\"${CMAKE_COMMAND}\" -E rm -f <TARGET>" "\"${PS3RT_ZIG}\" ar qc <TARGET> <OBJECTS>")
set(CMAKE_CXX_CREATE_STATIC_LIBRARY "\"${CMAKE_COMMAND}\" -E rm -f <TARGET>" "\"${PS3RT_ZIG}\" ar qc <TARGET> <OBJECTS>")
