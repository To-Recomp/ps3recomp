// Static analysis of one module placed at its load address: function discovery, jump tables, import thunks.
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "ps3rec/elf.hpp"

namespace ps3rec
{
// How a function was found (a function can have several origins).
enum Origin : uint32_t
{
    ORIGIN_ENTRY = 1,      // module entry / OPD of the ELF entry point
    ORIGIN_EXPORT = 2,     // exported (libent) or module-management function
    ORIGIN_OPD = 4,        // a function descriptor {entry, toc} found in data
    ORIGIN_CALL = 8,       // target of a `bl`
    ORIGIN_TAILCALL = 16,  // target of a `b` / `bc` that leaves its function
    ORIGIN_SWEEP = 32,     // found by sweeping unreferenced code for a prologue
    ORIGIN_IMPORT_STUB = 64 // an import call thunk named by the libstub table
};

struct Function
{
    uint32_t entry = 0;
    uint32_t end = 0;         // exclusive; [entry, end) holds all the instructions of the function
    uint32_t origins = 0;
    uint32_t toc = 0;         // r2 at entry as given by a descriptor (0 = the module TOC)
    bool import_thunk = false; // li/oris/lwz/lwz/lwz/mtctr/bctr sequence
    uint32_t import_slot = 0;  // address of the 4-byte slot the thunk loads its descriptor from
    bool truncated = false;    // ended at an undecodable word or the end of code
};

struct JumpTable
{
    uint32_t bctr = 0;                // address of the `bctr`
    uint32_t table = 0;               // address of the table in memory
    bool relative = false;            // entries are offsets added to a base
    std::vector<uint32_t> targets;    // distinct code addresses
    uint32_t count = 0;               // number of table entries
    bool bounded = false;             // the entry count came from the range check before the jump
};

struct AnalysisStats
{
    size_t functions = 0;
    std::map<uint32_t, size_t> by_origin;   // single origin bit -> functions having it
    size_t instructions = 0;                // decoded instructions inside functions
    size_t jump_tables_resolved = 0;
    size_t jump_tables_unresolved = 0;      // `bctr` that is neither a jump table nor an OPD tail call
    size_t indirect_tail_calls = 0;         // `bctr` after loading a descriptor (import thunks, function pointers)
    size_t indirect_calls = 0;              // `bctrl` / `blrl`
    size_t undecodable_in_functions = 0;
    size_t import_thunks = 0;
    size_t code_bytes = 0, covered_bytes = 0;
    std::set<uint32_t> tocs;                // r2 values seen in descriptors
};

struct Analysis
{
    uint32_t base = 0;
    uint32_t toc = 0;                       // the module TOC (r2)
    std::vector<std::pair<uint32_t, uint32_t>> code_ranges; // [begin, end) absolute
    std::map<uint32_t, Function> functions;
    std::map<uint32_t, JumpTable> jump_tables; // by bctr address
    std::vector<uint32_t> unresolved_bctr;
    AnalysisStats stats;
    // where each import's descriptor slot is, by absolute address -> index into Module::imports
    std::map<uint32_t, size_t> import_by_slot;
    std::map<uint32_t, size_t> import_by_stub;
};

struct AnalysisOptions
{
    bool sweep = true;
};

Analysis analyse(const Module& m, const Image& img, const AnalysisOptions& opt = AnalysisOptions());
} // namespace ps3rec
