add_library(ps3ppu STATIC ppu.cpp emit.cpp)
target_include_directories(ps3ppu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
ps3_warnings(ps3ppu)
