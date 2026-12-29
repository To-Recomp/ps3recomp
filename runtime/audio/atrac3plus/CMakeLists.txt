# ps3rt_atrac3p: ATRAC3+ decoder (port of FFmpeg's libavcodec/atrac3plus*) and the RIFF header parser. Plain C++17, no dependencies.
add_library(ps3rt_atrac3p STATIC atrac3plus.cpp atrac3plusdsp.cpp atrac3plusdec.cpp atrac.cpp header.cpp)
target_include_directories(ps3rt_atrac3p PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(ps3rt_atrac3p PUBLIC cxx_std_17)
ps3_warnings(ps3rt_atrac3p)
