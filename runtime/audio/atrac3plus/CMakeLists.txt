# ps3rt_atrac3p: ATRAC3+ decoder (port of FFmpeg's libavcodec/atrac3plus*) and the RIFF header parser. Plain C++17, no dependencies.
add_library(ps3rt_atrac3p STATIC atrac3plus.cpp atrac3plusdsp.cpp atrac3plusdec.cpp atrac.cpp header.cpp)
target_include_directories(ps3rt_atrac3p PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_features(ps3rt_atrac3p PUBLIC cxx_std_17)
ps3_warnings(ps3rt_atrac3p)

# Test (tests/atrac3p.cpp): header parser, robustness, and bit accuracy against FFmpeg when the disc sample is available.
if(NOT DEFINED BUILD_TESTING OR BUILD_TESTING)
  add_executable(test_atrac3p ${PROJECT_SOURCE_DIR}/tests/atrac3p.cpp)
  target_link_libraries(test_atrac3p PRIVATE ps3rt_atrac3p)
  target_include_directories(test_atrac3p PRIVATE ${PROJECT_SOURCE_DIR}/tests ${PROJECT_SOURCE_DIR}/runtime/tests)
  ps3_warnings(test_atrac3p)
  add_test(NAME atrac3p COMMAND test_atrac3p)
endif()
