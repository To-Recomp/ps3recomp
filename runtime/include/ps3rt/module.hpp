// What the run-time needs to know about a mapped module (produced by the loader that maps the player's ELF/PRX).
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "ps3rt/abi.hpp"
#include "ps3rt/memory.hpp"
#include "ps3rt/types.hpp"

namespace ps3rt {

// One field of a module (code immediate or data word) that holds the address of an imported variable, or of the descriptor of an
// imported function whose address the program takes.
struct ModImportRef {
  ea_t addr = 0;  // absolute address of the field
  u32 type = 0;   // R_PPC64_ADDR32 (1), ADDR16_LO (4), ADDR16_HI (5), ADDR16_HA (6), ADDR16_LO_DS (57)
  u32 addend = 0;
};

struct ModImport {
  std::string library;
  u32 nid = 0;
  ea_t stub_slot = 0;  // 4-byte slot the run-time fills with the descriptor (function) or variable address
  bool is_variable = false;
  std::vector<ModImportRef> refs;  // the fields the loader patches with the variable / function descriptor address
};

struct ModExport {
  std::string library;
  u32 nid = 0;
  ea_t addr = 0;  // OPD address (function) or variable address
  bool is_variable = false;
};

struct ModuleImage {
  std::vector<ModImport> imports;
  std::vector<ModExport> exports;
  ea_t start_opd = 0;  // module_start descriptor (0 = none)
  ea_t stop_opd = 0;
  ea_t prologue_opd = 0;  // module_prologue (0x0d10fd3f): runs static initialisers, then calls module_start(args, argp)
  ea_t epilogue_opd = 0;
  ea_t tls_addr = 0;   // PT_TLS image address
  u32 tls_filesz = 0;
  u32 tls_memsz = 0;
};

// Maps one translated module: reads the player's file from `game_dir`, writes the segments (with PRX relocations applied) at
// desc.base in `mem` (already committed by the caller) and fills `out`. Returns false with a message on failure.
using ModuleMapper =
    std::function<bool(const PS3ModuleDesc& desc, const std::string& game_dir, Memory& mem, ModuleImage& out, std::string& err)>;

}  // namespace ps3rt
