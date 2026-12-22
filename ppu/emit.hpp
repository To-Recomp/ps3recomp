// Translation of one PPU instruction to C++ against the ABI of include/ps3rt/abi.hpp.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "ppu.hpp"

namespace ppu
{
struct Env
{
    uint32_t fn_begin = 0, fn_end = 0; // the function being emitted covers [fn_begin, fn_end)
    // Host function name for a guest function entry address, empty when there is none.
    std::function<std::string(uint32_t)> func_name;
    // Targets of a resolved `bctr` jump table (guest addresses inside the function); null when unresolved.
    const std::vector<uint32_t>* jump_targets = nullptr;
    bool poll = true; // emit PS3RT_POLL() before backward branches
};

enum class Flow
{
    Next,    // control continues with the next instruction
    End,     // the instruction never falls through (b, blr, bctr, unimplemented)
    Unimpl   // untranslatable: emitted as ps3rt_unimplemented (implies End)
};

// Appends statements for `in` to `out` (each line tab indented, '\n' terminated).
Flow emit(const Insn& in, const Env& env, std::string& out);

struct FunctionSpec
{
    std::string name;                 // host function name
    uint32_t base = 0;                // guest entry address
    std::vector<uint32_t> words;      // instruction words (host order) covering the function
    std::function<std::string(uint32_t)> func_name;
    std::map<uint32_t, std::vector<uint32_t>> jump_tables; // address of a `bctr` -> its targets
    std::string fallthrough;          // host function that follows (called when the code runs off the end), may be empty
    bool poll = true;
    bool comments = true;             // keep the per-instruction disassembly comment
    std::vector<std::pair<uint32_t, uint32_t>> data; // [begin, end) address ranges inside the function that hold data (jump tables)
};

struct FunctionStats
{
    size_t insns = 0;
    size_t unimplemented = 0;
    std::map<std::string, size_t> unimplemented_what; // untranslated instruction -> count
    size_t jump_tables_used = 0;
    size_t indirect_unresolved = 0;   // `bctr` left to the run-time dispatcher
    std::vector<std::string> notes;   // address and reason of each untranslated instruction
};

// Emits `PPC_FUNC(name) { ... }` for the function.
void emit_function(const FunctionSpec& spec, std::string& out, FunctionStats* stats);
} // namespace ppu
