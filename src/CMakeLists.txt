add_library(ps3rec STATIC elf.cpp nid.cpp)
target_include_directories(ps3rec PUBLIC ${PROJECT_SOURCE_DIR}/include)
target_compile_definitions(ps3rec PRIVATE PS3REC_CONFIG_DIR="${PROJECT_SOURCE_DIR}/config")
ps3_warnings(ps3rec)
