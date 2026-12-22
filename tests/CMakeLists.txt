# Instruction semantics: hand-computed cases (ppu_cases.txt) are translated by the emitter, compiled and run.
add_executable(ppu-testgen ppu_testgen.cpp)
target_link_libraries(ppu-testgen PRIVATE ps3ppu)
ps3_warnings(ppu-testgen)

add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/ppu_cases_gen.cpp
  COMMAND ppu-testgen ${CMAKE_CURRENT_SOURCE_DIR}/ppu_cases.txt ${CMAKE_CURRENT_BINARY_DIR}/ppu_cases_gen.cpp
  DEPENDS ppu-testgen ${CMAKE_CURRENT_SOURCE_DIR}/ppu_cases.txt
  COMMENT "Generating PPU instruction tests")
add_executable(test_ppu_cases ${CMAKE_CURRENT_BINARY_DIR}/ppu_cases_gen.cpp)
target_link_libraries(test_ppu_cases PRIVATE ps3rt_abi)
if(NOT MSVC)
  target_compile_options(test_ppu_cases PRIVATE -O1 -Wall -Wno-unused-label -Wno-unused-variable -Wno-misleading-indentation -Wno-parentheses)
else()
  target_compile_options(test_ppu_cases PRIVATE /W3 /bigobj)
endif()
add_test(NAME ppu_cases COMMAND test_ppu_cases)

# The decoder against LLVM's assembler (skipped when llvm-mc is not installed).
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME ppu_roundtrip_fuzz COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ppu_roundtrip.py $<TARGET_FILE:ppu-dis> --fuzz 40)
  set_tests_properties(ppu_roundtrip_fuzz PROPERTIES SKIP_RETURN_CODE 77)
endif()

# Loader, NIDs, analysis and emitted jump tables on a synthetic PRX.
add_executable(test_front test_front.cpp)
target_link_libraries(test_front PRIVATE ps3rec ps3ppu)
ps3_warnings(test_front)
add_test(NAME front_end COMMAND test_front)

# Differential test of the instruction semantics against a reference emulator (tools/ppu_difftest.py).
add_executable(ppu-difftest-gen ppu_difftest_gen.cpp)
target_link_libraries(ppu-difftest-gen PRIVATE ps3ppu)
ps3_warnings(ppu-difftest-gen)

# Differential test against Unicorn/QEMU (needs a Unicorn built with the PPC64 CPU model fix, see README).
set(PS3_UNICORN_PYTHON "" CACHE FILEPATH "Python with a patched unicorn 2.x for tools/ppu_difftest.py")
if(PS3_UNICORN_PYTHON)
  add_test(NAME ppu_difftest COMMAND ${PS3_UNICORN_PYTHON} ${CMAKE_CURRENT_SOURCE_DIR}/../tools/ppu_difftest.py --build ${CMAKE_BINARY_DIR} --per-op 10 --states 8 --family all --work ${CMAKE_BINARY_DIR}/difftest)
endif()
