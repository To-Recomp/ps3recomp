# ps3rt_spu: SPU interpreter, MFC/channels and the lv2 thread group layer. Independent of the rest of the run-time (host services come in
# through ps3rt::spu::SystemHost), so the tests link only this library.
add_library(ps3rt_spu STATIC timed_wait.cpp profile.cpp spu_tables.cpp spu_interp.cpp spu_channels.cpp spu_system.cpp spu_elf.cpp spu_disasm.cpp spurs.cpp)
target_include_directories(ps3rt_spu PUBLIC ${PROJECT_SOURCE_DIR}/include PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
find_package(Threads REQUIRED)
target_link_libraries(ps3rt_spu PUBLIC Threads::Threads)
ps3_warnings(ps3rt_spu)

if(NOT DEFINED BUILD_TESTING OR BUILD_TESTING)
  file(GLOB PS3RT_SPU_TESTS CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/tests/spu_test_*.cpp)
  foreach(t ${PS3RT_SPU_TESTS})
    get_filename_component(tname ${t} NAME_WE)
    add_executable(${tname} ${t})
    target_link_libraries(${tname} PRIVATE ps3rt_spu)
    target_include_directories(${tname} PRIVATE ${PROJECT_SOURCE_DIR}/tests ${CMAKE_CURRENT_SOURCE_DIR})
    ps3_warnings(${tname})
    add_test(NAME ${tname} COMMAND ${tname})
  endforeach()
endif()
