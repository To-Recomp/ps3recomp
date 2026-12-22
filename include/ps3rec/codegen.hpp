// Code generation driver: plain PS3_GAME tree in, C++ sources for the run-time out.
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "ps3rec/analysis.hpp"
#include "ps3rec/elf.hpp"
#include "ps3rec/nid.hpp"

namespace ps3rec
{
// Module placement (config/modules.toml). An ET_EXEC always sits at its link address; PRX are placed one after the other
// starting at `first_base`, in `order` then alphabetically, each rounded up to `align` plus `gap` bytes, unless `bases`
// gives an explicit address.
struct Layout
{
    uint32_t first_base = 0x01000000;
    uint32_t align = 0x10000;
    uint32_t gap = 0x10000;
    std::vector<std::string> order;
    std::map<std::string, uint32_t> bases;
    bool load(const std::string& path, std::string& err);
};

struct LoadedModule
{
    Module mod;
    std::string rel_path;   // relative to PS3_GAME
    uint32_t base = 0;
    Image image;
    Analysis analysis;
};

struct GenOptions
{
    std::string game_dir;   // PS3_GAME
    std::string out_dir;
    std::string nids_path;  // empty: default
    std::string layout_path; // empty: default
    std::vector<std::string> only; // module names to translate (all when empty); all are always analysed for linkage
    bool comments = true;
    bool analyse_only = false;
    size_t functions_per_file = 150;
};

struct ModuleReport
{
    std::string name;
    uint32_t base = 0, size = 0;
    size_t functions = 0, instructions = 0;
    size_t jump_tables_resolved = 0, jump_tables_unresolved = 0, indirect_tail_calls = 0, indirect_calls = 0;
    size_t unimplemented_insns = 0;
    std::map<std::string, size_t> unimplemented_what;
    std::vector<std::string> notes; // first untranslated instructions
    size_t generated_bytes = 0, files = 0;
    AnalysisStats stats;
    size_t imports = 0, imports_named = 0;
};

struct ImportUse
{
    std::string library, name;
    uint32_t nid = 0;
    std::set<std::string> modules;
    bool resolved_in_game = false; // exported by another game module
    bool named = false;            // known SDK name
};

struct GenReport
{
    std::vector<ModuleReport> modules;
    std::map<std::pair<std::string, uint32_t>, ImportUse> imports; // (library, nid)
    // Imports (variables, functions whose address is taken) no game module exports: number of code references (ADDR16_LO/HA)
    // left unpatched, by (library, nid).
    std::map<std::pair<std::string, uint32_t>, unsigned> unresolved_import_code_refs;
};

bool generate(const GenOptions& opt, GenReport& report, std::string& err);
std::string format_report(const GenReport& r);
} // namespace ps3rec
