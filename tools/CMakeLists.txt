add_executable(ps3-info ps3_info.cpp)
target_link_libraries(ps3-info PRIVATE ps3rec)
ps3_warnings(ps3-info)
