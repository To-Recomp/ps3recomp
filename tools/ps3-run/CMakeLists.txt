# ps3-run: the runner of a translated game. `ps3rt_runner` is the reusable part (generated game projects link it);
# `ps3-run` is the executable, linked with the translated program given by -DPS3RT_GAME_LIB (a library defining ps3gen_modules)
# or, without one, with an empty module table that only prints how to translate and build a game.
add_library(ps3rt_runner STATIC runner.cpp)
target_include_directories(ps3rt_runner PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ps3rt_runner PUBLIC ps3rt_runtime ps3rec ps3rt_rsx)
target_compile_definitions(ps3rt_runner PRIVATE PS3REC_CONFIG_DIR="${PROJECT_SOURCE_DIR}/config")
ps3_warnings(ps3rt_runner)
if(WIN32)
  target_link_libraries(ps3rt_runner PUBLIC winmm)  # timeBeginPeriod
endif()
if(TARGET ps3rt_sdl)
  target_link_libraries(ps3rt_runner PUBLIC ps3rt_sdl)
  target_compile_definitions(ps3rt_runner PUBLIC PS3RT_SDL)
endif()

set(PS3RT_GAME_LIB "" CACHE FILEPATH "Library produced by ps3-gen for the game (defines ps3gen_modules)")
add_executable(ps3-run main.cpp)
target_link_libraries(ps3-run PRIVATE ps3rt_runner)
if(PS3RT_GAME_LIB)
  target_link_libraries(ps3-run PRIVATE ${PS3RT_GAME_LIB})
else()
  target_sources(ps3-run PRIVATE empty_modules.cpp)
endif()
ps3_warnings(ps3-run)

# Test: the runner without a translated program says so and exits 2.
add_test(NAME ps3_run_no_program COMMAND ps3-run /nonexistent)
set_tests_properties(ps3_run_no_program PROPERTIES WILL_FAIL FALSE PASS_REGULAR_EXPRESSION "no translated program linked")
