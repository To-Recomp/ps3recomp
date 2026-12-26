# spu_tables.cpp: the SPU decoder is shared with the run-time's interpreter
add_library(ps3rec STATIC elf.cpp nid.cpp analysis.cpp codegen.cpp spu_gen.cpp ${PROJECT_SOURCE_DIR}/runtime/spu/spu_tables.cpp)
target_include_directories(ps3rec PRIVATE ${PROJECT_SOURCE_DIR}/runtime/spu)
target_link_libraries(ps3rec PUBLIC ps3ppu)
target_include_directories(ps3rec PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_compile_definitions(ps3rec PRIVATE PS3REC_CONFIG_DIR="${PROJECT_SOURCE_DIR}/config")
ps3_warnings(ps3rec)
