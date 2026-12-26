// Translates the SPU ELF images embedded in a game's executables into C++ block functions (runtime/spu/spu_recomp.hpp).
#pragma once
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace ps3rec
{
struct SpuBlockSource
{
    uint32_t addr = 0;           // local store address
    std::vector<uint32_t> words; // architectural instruction words
};

// Basic blocks (at most 64 instructions) of every SPU ELF found inside `file`. A block ends after a branch, stop, channel access or
// sync, before an invalid word and before the target of a branch.
std::vector<SpuBlockSource> find_spu_blocks(const uint8_t* file, size_t size);

// Writes SPU_<n>.cpp files holding the blocks into `out_dir`; returns their base names. Every file defines `void ps3gen_spu_reg_<n>()`.
std::vector<std::string> write_spu_sources(const std::string& out_dir, const std::vector<SpuBlockSource>& blocks);
} // namespace ps3rec
