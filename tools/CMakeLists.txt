add_executable(ps3-info ps3_info.cpp)
target_link_libraries(ps3-info PRIVATE ps3rec)
ps3_warnings(ps3-info)

add_executable(ppu-dis ppu_dis.cpp)
target_link_libraries(ppu-dis PRIVATE ps3rec ps3ppu)
ps3_warnings(ppu-dis)

add_executable(ps3-gen ps3_gen.cpp)
target_link_libraries(ps3-gen PRIVATE ps3rec)
ps3_warnings(ps3-gen)
